// SPDX-License-Identifier: GPL-3.0-or-later
/*
  Monitor de Clima — ESP32 + 2 módulos semáforo (R/Y/G)
  https://github.com/Uzumy/monitor-clima-esp32

  MÓDULO 1 — PREVISÃO (agora + próximas N horas, padrão 3), fonte: Open-Meteo
    Cada cor é um indicador independente — amarelo e vermelho podem acender juntos.
    AMARELO (temperatura):
      fixo                     desconfortável (abaixo de "frio" ou acima de "calor")
      piscando                 extrema (abaixo de "frio extremo" ou acima de "calor extremo")
    VERMELHO (chuva):
      fixo                     chuva possível (garoa ou chance >= "chuva possível")
      piscando lento           chuva provável (chuva prevista ou chance >= "chuva provável")
      piscando rápido          trovoada
    VERDE                      só quando não há nada de temperatura nem de chuva (tempo bom)

  MÓDULO 2 — AVISOS OFICIAIS DO INMET para a cidade (os mesmos repassados à Defesa Civil)
    Considera avisos em vigor agora ou que começam nas próximas HORAS_ANTECEDENCIA horas.
    VERDE                      nenhum aviso
    AMARELO                    "Perigo Potencial"
    VERMELHO                   "Perigo"
    VERMELHO piscando rápido   "Grande Perigo"

  Nos dois módulos:
    VERDE piscando                 conectando ao Wi-Fi
    VERDE/AMARELO alternando       modo de configuração (portal Wi-Fi ativo)
    VERMELHO/AMARELO alternando    erro ao buscar os dados daquele módulo

  CONFIGURAÇÃO SEM ARDUINO IDE (portal Wi-Fi):
    - Se não conseguir entrar na rede salva, ou se você SEGURAR O BOTÃO BOOT POR 3 SEGUNDOS,
      a placa cria a rede "MonitorClima-XXXX" (senha: monitorclima).
      Conecte o celular/PC nela; a página de configuração abre sozinha
      (ou acesse http://192.168.4.1).
    - Com a placa já conectada na sua rede, a mesma página fica em
      http://monitorclima.local  (ou pelo IP mostrado no registro serial).
    - Tudo é salvo na memória da placa e sobrevive a desligamentos.

  ATUALIZAÇÃO DO PROGRAMA PELO WI-FI (OTA):
    - Com a placa conectada na rede, o programa pode ser regravado sem cabo (porta 3232,
      protegida pela senha SEGREDO_OTA_SENHA de segredos.h). Durante a atualização os módulos ficam amarelos com o verde
      piscando rápido — não desligue a placa.
    - Compilar SEMPRE com o esquema de partição "Minimal SPIFFS (1.9MB APP with OTA)":
      FQBN esp32:esp32:esp32:PartitionScheme=min_spiffs

  Ligação:
    Módulo 1 (PREVISÃO):  R -> D25   Y -> D26   G -> D27   GND -> GND
    Módulo 2 (AVISOS):    R -> D32   Y -> D33   G -> D14   GND -> GND

  Biblioteca necessária: ArduinoJson (Benoit Blanchon) v7.
  Placa: "ESP32 Dev Module".
*/

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <ArduinoOTA.h>
#include <ArduinoJson.h>
#include <time.h>
#include <esp_mac.h>

// Tipos definidos antes de tudo (o Arduino gera protótipos de funções no topo do arquivo)
struct Semaforo { uint8_t r, y, g; };

// A ordem importa: do menos grave para o mais grave (usada por maisGrave)
enum Estado { VERDE, AMARELO, AMARELO_PISCA, VERMELHO, VERMELHO_PISCA_LENTO,
              VERMELHO_PISCA_RAPIDO, ERRO, CONECTANDO, CONFIGURANDO };

// ===================== PADRÕES DE FÁBRICA =====================
// Usados só enquanto nada foi salvo pelo portal (ou após "Restaurar padrões").
// Senhas ficam em segredos.h (fora do GitHub). Copie segredos.exemplo.h para segredos.h e preencha.
#if __has_include("segredos.h")
#include "segredos.h"
#endif
#ifndef SEGREDO_WIFI_SSID
#define SEGREDO_WIFI_SSID ""      // vazio: a placa já liga no modo configuração
#endif
#ifndef SEGREDO_WIFI_PASS
#define SEGREDO_WIFI_PASS ""
#endif
#ifndef SEGREDO_OTA_SENHA
#define SEGREDO_OTA_SENHA ""      // vazio: atualização pelo Wi-Fi desativada
#endif
const char* WIFI_SSID = SEGREDO_WIFI_SSID;
const char* WIFI_PASS = SEGREDO_WIFI_PASS;

// Cidade padrão (troque pelo portal, ou defina a sua em segredos.h)
#ifndef CIDADE_PADRAO
#define CIDADE_PADRAO   "Brasília"
#define UF_PADRAO       "DF"
#define SLUG_PADRAO     "brasilia"       // nome sem acentos, minúsculo, com hífens
#define LAT_PADRAO      -15.7801f
#define LON_PADRAO      -47.9292f
#define GEOCODE_PADRAO  "5300108"        // código IBGE do município
#endif

const char* AP_SENHA  = "monitorclima";   // senha da rede de configuração (mín. 8 caracteres)
const char* NOME_MDNS = "monitorclima";   // -> http://monitorclima.local
const char* OTA_SENHA = SEGREDO_OTA_SENHA;  // senha da atualização do programa pelo Wi-Fi (porta 3232)

// Avisos do INMET (fixos no código)
const int  HORAS_ANTECEDENCIA = 24;   // avisos que começam em até X horas já acendem a luz
const bool AVISOS_SO_CHUVA    = false; // false = qualquer aviso; true = só chuva/tempestade/vento

const unsigned long RETENTATIVA_MS      = 60UL * 1000UL;        // após erro, tenta de novo em 1 min
const unsigned long PORTAL_BOTAO_MS     = 10UL * 60UL * 1000UL; // portal aberto pelo botão dura 10 min
const unsigned long TENTATIVA_WIFI_MS   = 20UL * 1000UL;        // tempo de cada tentativa de conexão
const int           FALHAS_PARA_PORTAL  = 2;                    // ~40 s sem conectar -> abre o portal
const uint8_t       PINO_BOOT = 0;
// ==============================================================

// ---------- Configuração salva na memória (NVS) ----------
struct Config {
  String ssid, senha;
  String cidade, uf, slug;   // slug = nome sem acentos para a busca no IBGE ("sao-paulo")
  float  lat, lon;
  String geocode;            // código IBGE do município
  bool   cidadePendente;     // cidade mudou e ainda falta descobrir coordenadas/código
  int    chuvaPossivel, chuvaProvavel;
  float  frio, calor, frioExt, calorExt;
  int    intervaloMin, horasPrev;
  int    brilho, brilhoNoite, noiteIni, noiteFim;
} cfg;

Preferences prefs;

void carregarConfig() {
  prefs.begin("monitor", true);
  cfg.ssid           = prefs.getString("ssid", WIFI_SSID);
  cfg.senha          = prefs.getString("senha", WIFI_PASS);
  cfg.cidade         = prefs.getString("cidade", CIDADE_PADRAO);
  cfg.uf             = prefs.getString("uf", UF_PADRAO);
  cfg.slug           = prefs.getString("slug", SLUG_PADRAO);
  cfg.lat            = prefs.getFloat("lat", LAT_PADRAO);
  cfg.lon            = prefs.getFloat("lon", LON_PADRAO);
  cfg.geocode        = prefs.getString("geocode", GEOCODE_PADRAO);
  cfg.cidadePendente = prefs.getBool("pendente", false);
  cfg.chuvaPossivel  = prefs.getInt("chPos", 30);
  cfg.chuvaProvavel  = prefs.getInt("chProv", 60);
  cfg.frio           = prefs.getFloat("frio", 14.0);
  cfg.calor          = prefs.getFloat("calor", 32.0);
  cfg.frioExt        = prefs.getFloat("frioExt", 8.0);
  cfg.calorExt       = prefs.getFloat("calorExt", 35.0);
  cfg.intervaloMin   = prefs.getInt("intervalo", 10);
  cfg.horasPrev      = prefs.getInt("horasPrev", 3);
  cfg.brilho         = prefs.getInt("brilho", 100);
  cfg.brilhoNoite    = prefs.getInt("brilhoNoite", 100);
  cfg.noiteIni       = prefs.getInt("noiteIni", 22);
  cfg.noiteFim       = prefs.getInt("noiteFim", 6);
  prefs.end();
}

void salvarConfig() {
  prefs.begin("monitor", false);
  prefs.putString("ssid", cfg.ssid);
  prefs.putString("senha", cfg.senha);
  prefs.putString("cidade", cfg.cidade);
  prefs.putString("uf", cfg.uf);
  prefs.putString("slug", cfg.slug);
  prefs.putFloat("lat", cfg.lat);
  prefs.putFloat("lon", cfg.lon);
  prefs.putString("geocode", cfg.geocode);
  prefs.putBool("pendente", cfg.cidadePendente);
  prefs.putInt("chPos", cfg.chuvaPossivel);
  prefs.putInt("chProv", cfg.chuvaProvavel);
  prefs.putFloat("frio", cfg.frio);
  prefs.putFloat("calor", cfg.calor);
  prefs.putFloat("frioExt", cfg.frioExt);
  prefs.putFloat("calorExt", cfg.calorExt);
  prefs.putInt("intervalo", cfg.intervaloMin);
  prefs.putInt("horasPrev", cfg.horasPrev);
  prefs.putInt("brilho", cfg.brilho);
  prefs.putInt("brilhoNoite", cfg.brilhoNoite);
  prefs.putInt("noiteIni", cfg.noiteIni);
  prefs.putInt("noiteFim", cfg.noiteFim);
  prefs.end();
}

// ---------- Semáforos ----------
const Semaforo MOD_PREVISAO = {25, 26, 27};
const Semaforo MOD_AVISOS   = {32, 33, 14};

Estado estadoPrevisao = CONECTANDO;   // VERDE = dados ok; ou ERRO/CONECTANDO
Estado alertaChuva = VERDE;           // VERDE (nada), VERMELHO, VERMELHO_PISCA_LENTO ou _RAPIDO
Estado alertaTemp  = VERDE;           // VERDE (nada), AMARELO ou AMARELO_PISCA
Estado estadoAvisos = CONECTANDO;

Estado maisGrave(Estado a, Estado b) { return a > b ? a : b; }

int dutyAtual = 255;   // brilho atual (0–255)

void iniciarSemaforo(const Semaforo& s) {
  ledcAttach(s.r, 5000, 8);
  ledcAttach(s.y, 5000, 8);
  ledcAttach(s.g, 5000, 8);
}

void acender(const Semaforo& s, bool r, bool y, bool g) {
  ledcWrite(s.r, r ? dutyAtual : 0);
  ledcWrite(s.y, y ? dutyAtual : 0);
  ledcWrite(s.g, g ? dutyAtual : 0);
}

void aplicar(const Semaforo& s, Estado e) {
  bool normal = (millis() / 500) % 2;
  bool lento  = (millis() / 1000) % 2;
  bool rapido = (millis() / 150) % 2;
  switch (e) {
    case VERDE:                 acender(s, 0, 0, 1); break;
    case AMARELO:               acender(s, 0, 1, 0); break;
    case AMARELO_PISCA:         acender(s, 0, normal, 0); break;
    case VERMELHO:              acender(s, 1, 0, 0); break;
    case VERMELHO_PISCA_LENTO:  acender(s, lento, 0, 0); break;
    case VERMELHO_PISCA_RAPIDO: acender(s, rapido, 0, 0); break;
    case ERRO:                  acender(s, normal, !normal, 0); break;
    case CONECTANDO:            acender(s, 0, 0, normal); break;
    case CONFIGURANDO:          acender(s, 0, normal, !normal); break;
  }
}

bool lampadaAcesa(Estado e) {
  switch (e) {
    case AMARELO: case VERMELHO: return true;
    case AMARELO_PISCA:          return (millis() / 500) % 2;
    case VERMELHO_PISCA_LENTO:   return (millis() / 1000) % 2;
    case VERMELHO_PISCA_RAPIDO:  return (millis() / 150) % 2;
    default:                     return false;
  }
}

const char* nomeEstado(Estado e) {
  switch (e) {
    case VERDE: return "VERDE";
    case AMARELO: return "AMARELO";
    case AMARELO_PISCA: return "AMARELO PISCANDO";
    case VERMELHO: return "VERMELHO";
    case VERMELHO_PISCA_LENTO: return "VERMELHO PISCANDO LENTO";
    case VERMELHO_PISCA_RAPIDO: return "VERMELHO PISCANDO RÁPIDO";
    case ERRO: return "ERRO";
    case CONFIGURANDO: return "CONFIGURANDO";
    default: return "CONECTANDO";
  }
}

// Teste ao ligar: cada cor acende sozinha por 1,5 s — primeiro o módulo 1, depois o módulo 2
void testeLuzes() {
  const Semaforo mods[2] = {MOD_PREVISAO, MOD_AVISOS};
  const char* nomes[2] = {"MÓDULO 1 (previsão): D25/D26/D27", "MÓDULO 2 (avisos): D32/D33/D14"};
  for (int m = 0; m < 2; m++) {
    Serial.printf("Teste de luzes — %s\n", nomes[m]);
    Serial.println("  VERMELHO"); acender(mods[m], 1, 0, 0); delay(1500);
    Serial.println("  AMARELO");  acender(mods[m], 0, 1, 0); delay(1500);
    Serial.println("  VERDE");    acender(mods[m], 0, 0, 1); delay(1500);
    acender(mods[m], 0, 0, 0); delay(500);
  }
}

// ---------- Hora local ----------
bool horaTexto(char* dest, time_t t) {
  struct tm tmLocal;
  if (!localtime_r(&t, &tmLocal) || tmLocal.tm_year < 120) return false;  // relógio não acertado
  strftime(dest, 17, "%Y-%m-%d %H:%M", &tmLocal);
  return true;
}

bool ehNoite() {
  if (cfg.noiteIni == cfg.noiteFim) return false;
  struct tm t;
  if (!getLocalTime(&t, 0)) return false;
  int h = t.tm_hour;
  if (cfg.noiteIni < cfg.noiteFim) return h >= cfg.noiteIni && h < cfg.noiteFim;
  return h >= cfg.noiteIni || h < cfg.noiteFim;     // ex.: 22h -> 6h
}

// ---------- Estado de rede / portal ----------
WebServer server(80);
DNSServer dns;
bool portalAtivo = false, portalPorFalha = false;
unsigned long portalInicio = 0;
bool tentandoWiFi = false, estavaConectado = false;
unsigned long inicioTentativa = 0;
int falhasWiFi = 0;
String nomeAP;
unsigned long reiniciarEm = 0;

// Textos para a página de status
String txtPrevisao = "ainda não atualizado", txtAvisos = "ainda não atualizado";
String txtUltima = "-", txtCidadeErro = "";

// Dados detalhados para o painel do portal
struct HoraPrev { char h[6]; float t; int p; int c; };
struct DiaPrev  { float tMin, tMax; int prob, cod; };
struct Painel {
  bool ok = false;
  char hora[6] = "--:--";
  float tAgora = 0, sensacao = 0; int umid = 0, codAgora = 0;
  float tMin = 0, tMax = 0; int prob = 0;     // janela de previsão (agora + N h)
  DiaPrev dia[2];                              // hoje e amanhã
  int nHoras = 0; HoraPrev horas[13];
} painel;

// Avisos do INMET para a cidade (sit: 0 em vigor, 1 começa nas próximas 24 h, 2 mais adiante, 3 ignorado)
struct AvisoInfo { char desc[48], sev[24], ini[17], fim[17]; uint8_t sit; Estado cor; bool conta; };
const int MAX_AVISOS = 8;
AvisoInfo avisos[MAX_AVISOS], avisosTmp[MAX_AVISOS];
int nAvisos = 0, nAvisosTmp = 0;
bool avisosOk = false;

const char* chaveEstado(Estado e) {
  switch (e) {
    case VERDE: return "verde";
    case AMARELO: return "amarelo";
    case AMARELO_PISCA: return "amarelo_pisca";
    case VERMELHO: return "vermelho";
    case VERMELHO_PISCA_LENTO: return "vermelho_lento";
    case VERMELHO_PISCA_RAPIDO: return "vermelho_rapido";
    case ERRO: return "erro";
    case CONFIGURANDO: return "configurando";
    default: return "conectando";
  }
}

bool conectado() { return WiFi.status() == WL_CONNECTED; }

void atualizarLuzes() {
  int pct = (conectado() && ehNoite()) ? cfg.brilhoNoite : cfg.brilho;
  if (portalAtivo && pct < 30) pct = 30;          // no modo configuração, sempre visível
  dutyAtual = pct * 255 / 100;

  if (portalAtivo) {
    aplicar(MOD_PREVISAO, CONFIGURANDO);
    aplicar(MOD_AVISOS, CONFIGURANDO);
    return;
  }
  if (!conectado()) {
    aplicar(MOD_PREVISAO, CONECTANDO);
    aplicar(MOD_AVISOS, CONECTANDO);
    return;
  }
  // Módulo 1: amarelo (temperatura) e vermelho (chuva) independentes; verde só se nenhum dos dois
  if (estadoPrevisao == ERRO || estadoPrevisao == CONECTANDO) {
    aplicar(MOD_PREVISAO, estadoPrevisao);
  } else {
    bool semAlerta = (alertaChuva == VERDE && alertaTemp == VERDE);
    acender(MOD_PREVISAO, lampadaAcesa(alertaChuva), lampadaAcesa(alertaTemp), semAlerta);
  }
  // Módulo 2: uma cor de cada vez, a do aviso mais grave
  aplicar(MOD_AVISOS, estadoAvisos);
}

// ---------- HTTP auxiliar ----------
String urlEncode(const String& s) {
  String r;
  const char* hex = "0123456789ABCDEF";
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') r += (char)c;
    else { r += '%'; r += hex[c >> 4]; r += hex[c & 15]; }
  }
  return r;
}

bool httpGet(const String& url, String& corpo) {
  WiFiClientSecure client;
  client.setInsecure();   // dados públicos; não valida certificado
  HTTPClient http;
  http.setTimeout(15000);
  if (!http.begin(client, url)) return false;
  int status = http.GET();
  if (status != 200) {
    Serial.printf("HTTP %d em %s\n", status, url.c_str());
    http.end();
    return false;
  }
  corpo = http.getString();
  http.end();
  return true;
}

// ---------- Descobrir coordenadas e código IBGE a partir do nome da cidade ----------
bool resolverCidade() {
  Serial.printf("Procurando cidade: %s/%s\n", cfg.cidade.c_str(), cfg.uf.c_str());
  String corpo;

  // 1) IBGE: código do município e nome oficial do estado
  if (!httpGet("https://servicodados.ibge.gov.br/api/v1/localidades/municipios/" + cfg.slug, corpo)) {
    txtCidadeErro = "Não consegui consultar o IBGE (tento de novo em 1 min).";
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, corpo)) { txtCidadeErro = "Resposta inválida do IBGE."; return false; }

  JsonArray lista;
  JsonDocument tmp;
  if (doc.is<JsonArray>()) lista = doc.as<JsonArray>();
  else if (doc.is<JsonObject>() && !doc["id"].isNull()) { lista = tmp.to<JsonArray>(); lista.add(doc.as<JsonObject>()); }

  long idIbge = 0;
  String nomeOficial, ufNome;
  for (JsonObject m : lista) {
    JsonObject uf = m["microrregiao"]["mesorregiao"]["UF"];
    if (uf.isNull()) uf = m["regiao-imediata"]["regiao-intermediaria"]["UF"];
    const char* sigla = uf["sigla"] | "";
    if (cfg.uf.equalsIgnoreCase(sigla)) {
      idIbge = m["id"] | 0L;
      nomeOficial = (const char*)(m["nome"] | "");
      ufNome = (const char*)(uf["nome"] | "");
      break;
    }
  }
  if (!idIbge) {
    txtCidadeErro = "Cidade \"" + cfg.cidade + "\" não encontrada em " + cfg.uf + ". Confira o nome e a UF.";
    cfg.cidadePendente = false;   // não adianta tentar de novo até corrigir
    salvarConfig();
    return false;
  }

  // 2) Open-Meteo: latitude e longitude (escolhe o resultado do mesmo estado)
  if (!httpGet("https://geocoding-api.open-meteo.com/v1/search?count=20&language=pt&countryCode=BR&name=" +
               urlEncode(nomeOficial), corpo)) {
    txtCidadeErro = "Não consegui consultar as coordenadas (tento de novo em 1 min).";
    return false;
  }
  JsonDocument geo;
  if (deserializeJson(geo, corpo)) { txtCidadeErro = "Resposta inválida da busca de coordenadas."; return false; }

  bool achou = false;
  for (JsonObject r : geo["results"].as<JsonArray>()) {
    if (ufNome.equalsIgnoreCase(r["admin1"] | "")) {
      cfg.lat = r["latitude"] | 0.0f;
      cfg.lon = r["longitude"] | 0.0f;
      achou = true;
      break;
    }
  }
  if (!achou) {
    txtCidadeErro = "Achei o código IBGE, mas não as coordenadas de " + nomeOficial + ".";
    cfg.cidadePendente = false;
    salvarConfig();
    return false;
  }

  cfg.cidade = nomeOficial;
  cfg.geocode = String(idIbge);
  cfg.cidadePendente = false;
  salvarConfig();
  txtCidadeErro = "";
  Serial.printf("Cidade ok: %s/%s  IBGE %s  (%.4f, %.4f)\n", cfg.cidade.c_str(), cfg.uf.c_str(),
                cfg.geocode.c_str(), cfg.lat, cfg.lon);
  return true;
}

// ================= MÓDULO 1: PREVISÃO (Open-Meteo) =================
bool ehTrovoada(int c) { return c >= 95; }
bool ehChuva(int c)    { return (c >= 61 && c <= 67) || (c >= 71 && c <= 77) || (c >= 80 && c <= 86); }
bool ehGaroa(int c)    { return c >= 51 && c <= 57; }

bool buscarPrevisao() {
  String url = "https://api.open-meteo.com/v1/forecast?latitude=" + String(cfg.lat, 4) +
               "&longitude=" + String(cfg.lon, 4) +
               "&current=temperature_2m,apparent_temperature,relative_humidity_2m,weather_code"
               "&hourly=precipitation_probability,weather_code,temperature_2m"
               "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"
               "&timezone=America%2FSao_Paulo&forecast_days=2";
  String corpo;
  if (!httpGet(url, corpo)) return false;

  JsonDocument doc;
  if (deserializeJson(doc, corpo)) { Serial.println("Open-Meteo: JSON inválido"); return false; }

  const char* agora = doc["current"]["time"];   // ex.: "2026-12-06T14:15"
  JsonObject hourly = doc["hourly"];
  JsonArray tempos = hourly["time"];
  JsonArray prob   = hourly["precipitation_probability"];
  JsonArray cod    = hourly["weather_code"];
  JsonArray temp   = hourly["temperature_2m"];
  if (!agora || tempos.isNull()) { Serial.println("Open-Meteo: resposta sem dados"); return false; }

  int idx = -1;
  for (int i = 0; i < (int)tempos.size(); i++) {
    const char* t = tempos[i];
    if (t && strncmp(t, agora, 13) == 0) { idx = i; break; }  // compara "AAAA-MM-DDTHH"
  }
  if (idx < 0) { Serial.println("Open-Meteo: hora atual não encontrada"); return false; }

  int ini = idx, fim = idx + cfg.horasPrev;
  if (fim >= (int)cod.size()) fim = cod.size() - 1;

  int maxProb = 0;
  float tMin = 99, tMax = -99;
  bool trovoada = false, chuva = false, garoa = false;
  for (int i = ini; i <= fim; i++) {
    int p = prob[i] | 0;
    int c = cod[i]  | 0;
    float t = temp[i] | 20.0f;
    if (p > maxProb) maxProb = p;
    if (t < tMin) tMin = t;
    if (t > tMax) tMax = t;
    trovoada |= ehTrovoada(c);
    chuva    |= ehChuva(c);
    garoa    |= ehGaroa(c);
  }

  // Luz vermelha: chuva
  Estado ch;
  if (trovoada)                                      ch = VERMELHO_PISCA_RAPIDO;
  else if (chuva || maxProb >= cfg.chuvaProvavel)    ch = VERMELHO_PISCA_LENTO;
  else if (garoa || maxProb >= cfg.chuvaPossivel)    ch = VERMELHO;
  else                                               ch = VERDE;

  // Luz amarela: temperatura
  Estado tp;
  if (tMin < cfg.frioExt || tMax > cfg.calorExt)     tp = AMARELO_PISCA;
  else if (tMin < cfg.frio || tMax > cfg.calor)      tp = AMARELO;
  else                                               tp = VERDE;

  alertaChuva = ch;
  alertaTemp  = tp;
  estadoPrevisao = VERDE;

  // Painel do portal
  JsonObject cur = doc["current"];
  strncpy(painel.hora, agora + 11, 5); painel.hora[5] = 0;
  painel.tAgora   = cur["temperature_2m"] | 0.0f;
  painel.sensacao = cur["apparent_temperature"] | 0.0f;
  painel.umid     = cur["relative_humidity_2m"] | 0;
  painel.codAgora = cur["weather_code"] | 0;
  painel.tMin = tMin;  painel.tMax = tMax;  painel.prob = maxProb;
  JsonObject daily = doc["daily"];
  for (int d = 0; d < 2; d++) {
    painel.dia[d].tMin = daily["temperature_2m_min"][d] | 0.0f;
    painel.dia[d].tMax = daily["temperature_2m_max"][d] | 0.0f;
    painel.dia[d].prob = daily["precipitation_probability_max"][d] | 0;
    painel.dia[d].cod  = daily["weather_code"][d] | 0;
  }
  painel.nHoras = 0;
  for (int i = ini; i <= fim && painel.nHoras < 13; i++) {
    HoraPrev& h = painel.horas[painel.nHoras++];
    const char* t = tempos[i];
    strncpy(h.h, t ? t + 11 : "--:--", 5); h.h[5] = 0;
    h.t = temp[i] | 0.0f;
    h.p = prob[i] | 0;
    h.c = cod[i]  | 0;
  }
  painel.ok = true;

  char linha[200];
  snprintf(linha, sizeof(linha), "%.5s → +%dh: chuva até %d%%%s%s%s, %.1f a %.1f °C",
           agora + 11, cfg.horasPrev, maxProb, trovoada ? ", trovoada" : "",
           chuva ? ", chuva" : "", garoa ? ", garoa" : "", tMin, tMax);
  txtPrevisao = String(linha) + " | chuva: " + (ch == VERDE ? "apagada" : nomeEstado(ch)) +
                " | temperatura: " + (tp == VERDE ? "apagada" : nomeEstado(tp));
  Serial.println("[PREVISÃO] " + txtPrevisao);
  return true;
}

// ================= MÓDULO 2: AVISOS (INMET) =================
/*
  O JSON do INMET tem ~450 KB, grande demais para a memória do ESP32. Por isso ele é lido
  em fluxo, caractere por caractere, guardando só os campos que interessam de cada aviso.
*/
struct LeitorAvisos {
  const char* janIni;
  const char* janFim;
  const char* geocode;

  int  profundidade = 0;
  bool dentroString = false, escape = false, esperandoChave = true, lendoChave = false;
  char chave[24];  int lenChave = 0;
  char valor[48];  int lenValor = 0;
  char token[12];  int lenToken = 0;

  bool afetaCidade = false;
  char inicio[17], fim[17], descricao[48], severidade[24];

  Estado resultado = VERDE;
  int avisosConsiderados = 0;
  String resumo;

  LeitorAvisos(const char* ini, const char* f, const char* geo) : janIni(ini), janFim(f), geocode(geo) {
    chave[0] = 0;
    limparAviso();
  }

  void limparAviso() {
    afetaCidade = false;
    inicio[0] = fim[0] = descricao[0] = severidade[0] = 0;
  }

  void copiar(char* dest, size_t tam) { strncpy(dest, valor, tam - 1); dest[tam - 1] = 0; }

  void conferirToken() {
    token[lenToken] = 0;
    if (!strcmp(token, geocode)) afetaCidade = true;
    lenToken = 0;
  }

  void fimDeString() {
    if (lendoChave) { chave[lenChave] = 0; return; }
    valor[lenValor] = 0;
    if      (!strcmp(chave, "geocodes"))   conferirToken();
    else if (!strcmp(chave, "inicio"))     copiar(inicio, sizeof(inicio));
    else if (!strcmp(chave, "fim"))        copiar(fim, sizeof(fim));
    else if (!strcmp(chave, "descricao"))  copiar(descricao, sizeof(descricao));
    else if (!strcmp(chave, "severidade")) copiar(severidade, sizeof(severidade));
  }

  bool ehDeChuva() {
    return strstr(descricao, "Chuv") || strstr(descricao, "chuv") ||
           strstr(descricao, "Tempestade") || strstr(descricao, "Vendaval") ||
           strstr(descricao, "Granizo") || strstr(descricao, "Ciclone");
  }

  void fimDeAviso() {
    if (afetaCidade && inicio[0] && fim[0]) {
      bool tipoOk   = !AVISOS_SO_CHUVA || ehDeChuva();
      bool naJanela = strcmp(inicio, janFim) <= 0 && strcmp(fim, janIni) >= 0;
      bool emVigor  = strcmp(inicio, janIni) <= 0 && strcmp(fim, janIni) >= 0;

      if (tipoOk && naJanela) {
        Estado e = AMARELO;                                   // "Perigo Potencial"
        if (!strcmp(severidade, "Perigo"))        e = VERMELHO;
        if (!strcmp(severidade, "Grande Perigo")) e = VERMELHO_PISCA_RAPIDO;
        resultado = maisGrave(resultado, e);
        avisosConsiderados++;
      }

      if (nAvisosTmp < MAX_AVISOS) {
        AvisoInfo& a = avisosTmp[nAvisosTmp++];
        strncpy(a.desc, descricao, sizeof(a.desc));    a.desc[sizeof(a.desc) - 1] = 0;
        strncpy(a.sev, severidade, sizeof(a.sev));     a.sev[sizeof(a.sev) - 1] = 0;
        strncpy(a.ini, inicio, sizeof(a.ini));         a.ini[sizeof(a.ini) - 1] = 0;
        strncpy(a.fim, fim, sizeof(a.fim));            a.fim[sizeof(a.fim) - 1] = 0;
        a.sit   = !tipoOk ? 3 : emVigor ? 0 : naJanela ? 1 : 2;
        a.conta = tipoOk && naJanela;
        a.cor   = !strcmp(severidade, "Grande Perigo") ? VERMELHO_PISCA_RAPIDO :
                  !strcmp(severidade, "Perigo") ? VERMELHO : AMARELO;
      }

      const char* situacao = !tipoOk ? "ignorado: não é de chuva" :
                             emVigor ? "EM VIGOR" :
                             naJanela ? "começa em breve" : "mais adiante, ainda não conta";
      char linha[200];
      snprintf(linha, sizeof(linha), "%s (%s), de %s até %s [%s]", descricao, severidade, inicio, fim, situacao);
      Serial.printf("  INMET: %s\n", linha);
      if (resumo.length() < 600) { if (resumo.length()) resumo += "\n"; resumo += linha; }
    }
    limparAviso();
  }

  void processar(char c) {
    if (dentroString) {
      if (escape) { escape = false; return; }
      if (c == '\\') { escape = true; return; }
      if (c == '"') { dentroString = false; fimDeString(); return; }
      if (lendoChave) {
        if (lenChave < (int)sizeof(chave) - 1) chave[lenChave++] = c;
      } else {
        if (lenValor < (int)sizeof(valor) - 1) valor[lenValor++] = c;
        if (!strcmp(chave, "geocodes")) {
          if (c == ',') conferirToken();
          else if (lenToken < (int)sizeof(token) - 1) token[lenToken++] = c;
        }
      }
      return;
    }
    switch (c) {
      case '"':
        dentroString = true;
        lendoChave = esperandoChave;
        if (lendoChave) lenChave = 0; else { lenValor = 0; lenToken = 0; }
        break;
      case ':': esperandoChave = false; break;
      case ',': esperandoChave = true;  break;
      case '{':
        profundidade++;
        esperandoChave = true;
        if (profundidade == 3) limparAviso();   // { raiz } -> [ lista ] -> { aviso }
        break;
      case '}':
        if (profundidade == 3) fimDeAviso();
        profundidade--;
        break;
      case '[': profundidade++; esperandoChave = false; break;
      case ']': profundidade--; break;
    }
  }
};

bool buscarAvisos() {
  char janIni[17], janFim[17];
  time_t agora = time(nullptr);
  if (!horaTexto(janIni, agora) || !horaTexto(janFim, agora + HORAS_ANTECEDENCIA * 3600L)) {
    Serial.println("INMET: relógio ainda não sincronizado");
    return false;
  }

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(20000);
  http.useHTTP10(true);   // evita resposta "chunked", para ler o fluxo cru com segurança
  if (!http.begin(client, "https://apiprevmet3.inmet.gov.br/avisos/ativos")) return false;
  int status = http.GET();
  if (status != 200) {
    Serial.printf("INMET: HTTP %d\n", status);
    http.end();
    return false;
  }

  Serial.printf("[AVISOS %s → %s]\n", janIni, janFim);
  nAvisosTmp = 0;
  LeitorAvisos leitor(janIni, janFim, cfg.geocode.c_str());
  WiFiClient* fluxo = http.getStreamPtr();
  uint8_t buf[512];
  unsigned long ultimoDado = millis();
  long restante = http.getSize();
  bool completo = true;

  while (http.connected() && (restante > 0 || restante == -1)) {
    size_t disp = fluxo->available();
    if (disp) {
      int n = fluxo->readBytes(buf, min(disp, sizeof(buf)));
      for (int i = 0; i < n; i++) leitor.processar((char)buf[i]);
      if (restante > 0) restante -= n;
      ultimoDado = millis();
    } else {
      if (millis() - ultimoDado > 15000) { Serial.println("INMET: tempo esgotado"); completo = false; break; }
      delay(2);
    }
    atualizarLuzes();   // mantém o pisca-pisca durante o download
  }
  http.end();
  if (restante > 0 || !completo) return false;

  estadoAvisos = leitor.resultado;
  memcpy(avisos, avisosTmp, sizeof(avisos));
  nAvisos = nAvisosTmp;
  txtAvisos = String(nomeEstado(estadoAvisos)) + "\n" +
              (leitor.resumo.length() ? leitor.resumo : String("nenhum aviso para a cidade"));
  Serial.printf("  -> %s\n", nomeEstado(estadoAvisos));
  return true;
}

// ---------- Atualização completa ----------
bool atualizar() {
  Serial.println("\n===== Atualização =====");
  bool okPrevisao = buscarPrevisao();
  if (!okPrevisao) { estadoPrevisao = ERRO; painel.ok = false; txtPrevisao = "ERRO ao buscar a previsão"; }

  bool okAvisos = buscarAvisos();
  avisosOk = okAvisos;
  if (!okAvisos) { estadoAvisos = ERRO; txtAvisos = "ERRO ao buscar os avisos do INMET"; }

  char agora[17];
  if (horaTexto(agora, time(nullptr))) txtUltima = agora;
  return okPrevisao && okAvisos;
}

// ================= PORTAL DE CONFIGURAÇÃO =================
const char PAGINA[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="pt-BR"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Monitor de Clima</title>
<style>
body{font-family:system-ui,-apple-system,Segoe UI,sans-serif;background:#f3f4f6;color:#1f2937;margin:0;padding:14px}
main{max-width:540px;margin:auto}
h1{font-size:1.35em;margin:.3em 0 .1em}
.sub{color:#6b7280;margin:0 0 6px;font-size:.92em}
section{background:#fff;border-radius:12px;padding:14px 16px;margin:12px 0;box-shadow:0 1px 3px rgba(0,0,0,.08)}
h2{font-size:1.02em;margin:0 0 8px}
label{display:block;font-size:.88em;margin:10px 0 4px;color:#374151}
input,select{width:100%;box-sizing:border-box;padding:9px;border:1px solid #d1d5db;border-radius:8px;font-size:1em;background:#fff}
.lin{display:flex;gap:10px}.lin>div{flex:1}
small{color:#6b7280;display:block;margin-top:4px}
button{width:100%;padding:12px;border:0;border-radius:10px;font-size:1em;margin-top:10px;cursor:pointer}
.pri{background:#2563eb;color:#fff}.sec{background:#e5e7eb;color:#111827}.lnk{background:none;color:#2563eb;padding:6px;margin:4px 0 0}
#st p{margin:4px 0;font-size:.92em}
.mod{display:flex;gap:14px;align-items:flex-start}.mod .tx{flex:1}
.sem{display:inline-flex;flex-direction:column;gap:6px;background:#1f2937;padding:7px;border-radius:12px;flex:none}
.sem .d{width:20px;height:20px;margin:0}.sem .o{background:#374151}
.kv{display:grid;grid-template-columns:1fr 1fr;gap:8px;margin-top:12px}
.kv div{background:#f9fafb;border-radius:8px;padding:8px 10px;font-size:.85em;color:#4b5563}
.kv b{display:block;font-size:1.3em;color:#111827;margin:2px 0}
.hr{width:100%;border-collapse:collapse;font-size:.86em;margin-top:12px}
.hr th{color:#6b7280;font-weight:500;text-align:left;padding:4px}.hr td{padding:4px;border-top:1px solid #f0f0f0}
.av{display:flex;gap:10px;border-top:1px solid #f0f0f0;padding:9px 0 3px;font-size:.9em}
.mut{color:#6b7280;font-size:.88em}
.rede{display:flex;justify-content:space-between;gap:10px;background:#f9fafb;color:#111827;padding:11px 12px;margin-top:6px;text-align:left;border:1px solid #e5e7eb}
.rede:hover{background:#eff6ff;border-color:#93c5fd}
.ok{color:#047857}.err{color:#b91c1c}
details summary{cursor:pointer;font-weight:600;font-size:1.02em}
.man h3{font-size:.95em;margin:14px 0 6px}
.man table{width:100%;border-collapse:collapse;font-size:.9em}
.man td{padding:5px 4px;border-top:1px solid #f0f0f0;vertical-align:top}
.man td:first-child{white-space:nowrap;width:1%;padding-right:10px}
.man p{font-size:.9em;margin:6px 0}
.d{display:inline-block;width:13px;height:13px;border-radius:50%;margin-right:2px;vertical-align:-2px;box-shadow:inset 0 0 0 1px rgba(0,0,0,.15)}
.r{background:#ef4444}.y{background:#facc15}.g{background:#22c55e}.o{background:#e5e7eb}
.pl{animation:pis 2s steps(1) infinite}.pn{animation:pis 1s steps(1) infinite}.pr{animation:pis .3s steps(1) infinite}
.alt1{animation:alt 1s steps(1) infinite}.alt2{animation:alt 1s steps(1) infinite reverse}
@keyframes pis{50%{opacity:.12}}
@keyframes alt{0%{opacity:1}50%{opacity:.12}}
</style></head><body><main>
<h1>Monitor de Clima</h1>
<p class="sub">Configuração do ESP32</p>

<div id="st"><section><h2>Status</h2><p>Carregando…</p></section></div>

<section class="man"><details><summary>Manual: o que cada luz significa</summary>

<h3>Módulo 1: Previsão (agora + próximas <span data-k="horasPrev">3</span> h)</h3>
<p>Cada cor é um indicador independente: vermelho e amarelo podem acender juntos.</p>
<table>
<tr><td><span class="d g"></span> Verde</td><td><b>Tempo bom</b>: sem chuva e temperatura confortável. Só acende quando vermelho e amarelo estão apagados.</td></tr>
<tr><td><span class="d r"></span> Fixo</td><td><b>Chuva possível</b>: chance de <span data-k="chPos">30</span>% ou mais, ou garoa.</td></tr>
<tr><td><span class="d r pl"></span> Pisca lento</td><td><b>Chuva provável</b>: chance de <span data-k="chProv">60</span>% ou mais, ou chuva prevista.</td></tr>
<tr><td><span class="d r pr"></span> Pisca rápido</td><td><b>Trovoada</b> prevista.</td></tr>
<tr><td><span class="d y"></span> Fixo</td><td><b>Temperatura desconfortável</b>: abaixo de <span data-k="frio">14</span> °C ou acima de <span data-k="calor">32</span> °C.</td></tr>
<tr><td><span class="d y pn"></span> Piscando</td><td><b>Temperatura extrema</b>: abaixo de <span data-k="frioExt">8</span> °C ou acima de <span data-k="calorExt">35</span> °C.</td></tr>
</table>

<h3>Módulo 2: Avisos oficiais do INMET (agora e próximas 24 h)</h3>
<p>Avisos meteorológicos do INMET para a cidade configurada, os mesmos repassados à Defesa Civil. Mostra a cor do aviso mais grave.</p>
<table>
<tr><td><span class="d g"></span> Verde</td><td>Nenhum aviso.</td></tr>
<tr><td><span class="d y"></span> Amarelo</td><td><b>Perigo Potencial</b>: risco baixo, fique atento.</td></tr>
<tr><td><span class="d r"></span> Vermelho</td><td><b>Perigo</b>: risco considerável de danos.</td></tr>
<tr><td><span class="d r pr"></span> Pisca rápido</td><td><b>Grande Perigo</b>: risco alto. Siga as orientações da Defesa Civil (199).</td></tr>
</table>

<h3>Sinais do sistema (nos dois módulos)</h3>
<table>
<tr><td><span class="d r"></span><span class="d y"></span><span class="d g"></span></td><td><b>Ao ligar</b>: teste de cores em sequência, primeiro no módulo 1 e depois no módulo 2.</td></tr>
<tr><td><span class="d g pn"></span></td><td><b>Conectando</b> ao Wi-Fi.</td></tr>
<tr><td><span class="d y alt1"></span><span class="d g alt2"></span></td><td><b>Modo configuração</b>: a rede <b>MonitorClima</b> está aberta (senha <b>monitorclima</b>).</td></tr>
<tr><td><span class="d r alt1"></span><span class="d y alt2"></span></td><td><b>Erro</b> ao buscar os dados daquele módulo. A placa tenta de novo em 1 minuto.</td></tr>
<tr><td><span class="d y"></span><span class="d g pr"></span></td><td><b>Atualizando o programa</b> pelo Wi-Fi. <b>Não desligue a placa.</b></td></tr>
</table>

<h3>Dicas</h3>
<p>• <b>Abrir a configuração</b>: segure o botão <b>BOOT</b> da placa por 3 segundos, ou acesse <b>http://monitorclima.local</b> na mesma rede.</p>
<p>• <b>Outra rede</b>: se a placa não conseguir entrar na rede salva, ela abre o modo configuração sozinha em cerca de 40 segundos.</p>
<p>• <b>À noite</b> (das <span data-k="noiteIni">22</span> h às <span data-k="noiteFim">6</span> h) o brilho muda para <span data-k="brilhoNoite">100</span>% (0% = apagado).</p>
<p>• A previsão é atualizada a cada <span data-k="intervalo">10</span> minutos.</p>
</details></section>

<form method="post" action="/salvar" onsubmit="return preparar()">
<section><h2>Wi-Fi</h2>
<label for="ssid">Nome da rede (2,4 GHz)</label>
<input id="ssid" name="ssid" autocomplete="off" required>
<div id="redes"></div>
<button type="button" class="lnk" onclick="procurar()">Procurar redes próximas</button>
<label for="senha">Senha</label>
<input id="senha" name="senha" type="password" autocomplete="new-password">
<small>Deixe em branco para manter a senha atual. Se trocar de rede e ela não tiver senha, deixe em branco.</small>
</section>

<section><h2>Cidade</h2>
<div class="lin"><div style="flex:3"><label for="cidade">Cidade</label><input id="cidade" name="cidade" required></div>
<div><label for="uf">UF</label><select id="uf" name="uf"></select></div></div>
<small id="cidinfo"></small>
<input type="hidden" id="slug" name="slug">
</section>

<section><h2>Chuva (luz vermelha do módulo 1)</h2>
<div class="lin"><div><label>Chuva possível a partir de (%)</label><input type="number" name="chPos" min="1" max="100"></div>
<div><label>Chuva provável a partir de (%)</label><input type="number" name="chProv" min="1" max="100"></div></div>
<small>Possível = vermelho fixo · Provável = piscando lento · Trovoada = piscando rápido</small>
</section>

<section><h2>Temperatura (luz amarela do módulo 1)</h2>
<div class="lin"><div><label>Frio abaixo de (°C)</label><input type="number" step="0.5" name="frio"></div>
<div><label>Calor acima de (°C)</label><input type="number" step="0.5" name="calor"></div></div>
<div class="lin"><div><label>Frio extremo abaixo de (°C)</label><input type="number" step="0.5" name="frioExt"></div>
<div><label>Calor extremo acima de (°C)</label><input type="number" step="0.5" name="calorExt"></div></div>
<small>Desconfortável = amarelo fixo · Extremo = amarelo piscando</small>
</section>

<section><h2>Atualização</h2>
<div class="lin"><div><label>Atualizar a cada (min)</label><input type="number" name="intervalo" min="5" max="120"></div>
<div><label>Horas de previsão</label><input type="number" name="horasPrev" min="1" max="12"></div></div>
</section>

<section><h2>Brilho</h2>
<label>Brilho normal: <b id="bv"></b>%</label><input type="range" name="brilho" min="10" max="100" step="5" oninput="bv.textContent=this.value">
<label>Brilho à noite: <b id="bnv"></b>% <small style="display:inline">(0 = luzes apagadas)</small></label>
<input type="range" name="brilhoNoite" min="0" max="100" step="5" oninput="bnv.textContent=this.value">
<div class="lin"><div><label>Noite começa às (h)</label><input type="number" name="noiteIni" min="0" max="23"></div>
<div><label>Noite termina às (h)</label><input type="number" name="noiteFim" min="0" max="23"></div></div>
</section>

<button class="pri" type="submit">Salvar e reiniciar</button>
</form>
<form method="post" action="/padrao" onsubmit="return confirm('Apagar todas as configurações salvas e voltar aos padrões de fábrica?')">
<button class="sec" type="submit">Restaurar padrões de fábrica</button>
</form>
</main>
<script>
const UFS="AC AL AP AM BA CE DF ES GO MA MT MS MG PA PB PR PE PI RJ RN RS RO RR SC SP SE TO".split(" ");
const $=s=>document.querySelector(s);
UFS.forEach(u=>$("#uf").add(new Option(u,u)));
let cidadeOrig="",ufOrig="";
fetch("/api/config").then(r=>r.json()).then(c=>{
  for(const k in c){const e=document.getElementsByName(k)[0];if(e&&e.type!=="password")e.value=c[k];}
  bv.textContent=c.brilho;bnv.textContent=c.brilhoNoite;
  document.querySelectorAll("[data-k]").forEach(e=>{if(c[e.dataset.k]!==undefined)e.textContent=c[e.dataset.k];});
  cidadeOrig=c.cidade;ufOrig=c.uf;
  $("#cidinfo").textContent=c.pendente?"Aguardando conexão para localizar a cidade.":
    "Atual: "+c.cidade+"/"+c.uf+" · IBGE "+c.geocode+" · "+(+c.lat).toFixed(3)+", "+(+c.lon).toFixed(3);
});
const COD={0:"Céu limpo",1:"Predomínio de sol",2:"Parcialmente nublado",3:"Nublado",45:"Neblina",48:"Neblina",
51:"Garoa fraca",53:"Garoa",55:"Garoa forte",56:"Garoa congelante",57:"Garoa congelante",61:"Chuva fraca",63:"Chuva moderada",
65:"Chuva forte",66:"Chuva congelante",67:"Chuva congelante",71:"Neve",73:"Neve",75:"Neve",77:"Neve",80:"Pancadas fracas",
81:"Pancadas de chuva",82:"Pancadas fortes",85:"Neve",86:"Neve",95:"Trovoada",96:"Trovoada com granizo",99:"Trovoada com granizo"};
const cod=c=>COD[c]||"Código "+c;
const LUZ={verde:["","","g"],amarelo:["","y",""],amarelo_pisca:["","y pn",""],vermelho:["r","",""],
 vermelho_lento:["r pl","",""],vermelho_rapido:["r pr","",""],erro:["r alt1","y alt2",""],
 conectando:["","","g pn"],configurando:["","y alt1","g alt2"]};
const TCH={verde:"apagada · sem chuva prevista",vermelho:"acesa fixa · chuva possível",
 vermelho_lento:"piscando lento · chuva provável",vermelho_rapido:"piscando rápido · trovoada"};
const TTP={verde:"apagada · temperatura confortável",amarelo:"acesa fixa · temperatura desconfortável",
 amarelo_pisca:"piscando · temperatura extrema"};
const TAV={verde:"Verde: nenhum aviso",amarelo:"Amarelo: Perigo Potencial",vermelho:"Vermelho: Perigo",
 vermelho_rapido:"Vermelho piscando rápido: Grande Perigo",erro:"Erro ao consultar o INMET (tenta de novo em 1 min)",
 conectando:"Aguardando a primeira consulta"};
const SIT=["Em vigor agora","Começa nas próximas 24 h","Começa depois de 24 h · ainda não acende","Ignorado"];
const CORAV={amarelo:"acende amarelo",vermelho:"acende vermelho",vermelho_rapido:"acende vermelho piscando rápido"};
const sem=c=>'<div class="sem">'+c.map(x=>'<span class="d '+(x||"o")+'"></span>').join("")+"</div>";
const C=n=>(+n).toFixed(1).replace(".",",")+" °C";
const DT=t=>t.slice(8,10)+"/"+t.slice(5,7)+" "+t.slice(11,16);
function sist(s){return s.portal?LUZ.configurando:!s.conectado?LUZ.conectando:null;}
function luz1(s){const L=s.luzes,x=sist(s);if(x)return x;if(L.prev!="verde")return LUZ[L.prev];
  return [LUZ[L.chuva][0],LUZ[L.temp][1],L.chuva=="verde"&&L.temp=="verde"?"g":""];}
function luz2(s){return sist(s)||LUZ[s.luzes.avisos];}
function status(){fetch("/api/status").then(r=>r.json()).then(s=>{
  const L=s.luzes,p=s.prev,a=s.inmet;
  let h="<section><h2>Status</h2>";
  h+=s.conectado?"<p class=ok>Conectado à rede <b>"+esc(s.rede)+"</b> · IP "+s.ip+"</p>"
                :"<p class=err>Sem conexão com a rede <b>"+esc(s.rede)+"</b></p>";
  if(s.portal)h+="<p>Modo configuração ativo (rede <b>"+esc(s.ap)+"</b>)</p>";
  if(s.erroCidade)h+="<p class=err>"+esc(s.erroCidade)+"</p>";
  h+="<p class=mut>Última atualização: "+(s.ultima=="-"?"ainda não atualizado":DT(s.ultima))+
     " · esta página se atualiza sozinha</p></section>";

  // Módulo 1
  h+="<section><h2>Módulo 1 · Previsão para "+esc(s.cidade)+"</h2><div class=mod>"+sem(luz1(s))+"<div class=tx>";
  if(p.ok){
    h+="<p><span class='d r'></span> <b>Vermelho (chuva)</b>: "+TCH[L.chuva]+"</p>";
    h+="<p><span class='d y'></span> <b>Amarelo (temperatura)</b>: "+TTP[L.temp]+"</p>";
    h+="<p><span class='d g'></span> <b>Verde (tempo bom)</b>: "+(L.chuva=="verde"&&L.temp=="verde"?"aceso":"apagado")+"</p>";
  }else h+="<p class=err>"+(L.prev=="erro"?"Erro ao buscar a previsão (tenta de novo em 1 min)":"Aguardando a primeira previsão")+"</p>";
  h+="</div></div>";
  if(p.ok){
    const D=(n,d)=>"<div>"+n+"<b>"+C(d[0])+" a "+C(d[1])+"</b>Chuva até "+d[2]+"% · "+cod(d[3])+"</div>";
    h+="<div class=kv>";
    h+="<div>Agora ("+p.hora+")<b>"+C(p.t)+"</b>Sensação "+C(p.sens)+" · umidade "+p.umid+"%<br>"+cod(p.cod)+"</div>";
    h+="<div>Próximas "+s.horasPrev+" h<b>"+C(p.tMin)+" a "+C(p.tMax)+"</b>Chuva até "+p.prob+"%</div>";
    h+=D("Hoje",p.dias[0])+D("Amanhã",p.dias[1])+"</div>";
    h+="<table class=hr><tr><th>Hora</th><th>Temp.</th><th>Chuva</th><th>Condição</th></tr>";
    p.horas.forEach((x,i)=>{h+="<tr><td>"+(i?x[0]:x[0]+" <span class=mut>agora</span>")+"</td><td>"+C(x[1])+
      "</td><td>"+x[2]+"%</td><td>"+cod(x[3])+"</td></tr>";});
    h+="</table>";
  }
  h+="</section>";

  // Módulo 2
  h+="<section><h2>Módulo 2 · Avisos do INMET</h2><div class=mod>"+sem(luz2(s))+"<div class=tx>";
  h+="<p><b>"+(TAV[L.avisos]||"")+"</b></p>";
  if(a.ok&&!a.lista.length)h+="<p>Nenhum aviso do INMET para "+esc(s.cidade)+" agora ou nas próximas 24 h.</p>";
  if(a.ok&&a.lista.length)h+="<p>"+a.lista.length+" aviso(s) para a cidade. Vale o mais grave entre os que estão em vigor ou começam em até 24 h.</p>";
  h+="</div></div>";
  if(a.ok)a.lista.forEach(v=>{
    const d=v.conta?LUZ[v.cor].find(x=>x):"o";
    h+="<div class=av><span class='d "+d+"'></span><div><b>"+esc(v.d)+"</b> · "+esc(v.s)+
       "<br><span class=mut>"+DT(v.i)+" até "+DT(v.f)+" · "+SIT[v.sit]+"</span>"+
       (v.conta?"<br>"+CORAV[v.cor]:"<br><span class=mut>Quando começar: "+CORAV[v.cor]+"</span>")+"</div></div>";
  });
  h+="<p class=mut style='margin-top:10px'>Cor de cada nível: <span class='d y'></span> Perigo Potencial · "+
     "<span class='d r'></span> Perigo · <span class='d r pr'></span> Grande Perigo (piscando rápido)</p></section>";
  $("#st").innerHTML=h;
}).catch(()=>{});}
function esc(t){return String(t).replace(/[&<>"]/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;"}[c]));}
status();setInterval(status,15000);
function procurar(){
  const b=event.target;b.textContent="Procurando…";
  fetch("/api/redes").then(r=>r.json()).then(l=>{
    const d=$("#redes");d.innerHTML="";
    const sinal=r=>r>=-60?"forte":r>=-72?"bom":r>=-82?"fraco":"muito fraco";
    l.forEach(x=>{
      const e=document.createElement("button");e.type="button";e.className="rede";
      e.innerHTML="<span><b>"+esc(x.n)+"</b>"+(x.n==$("#ssid").value?" <span class=mut>(atual)</span>":"")+
        "</span><span class=mut>"+(x.o?"aberta":"com senha")+" · sinal "+sinal(x.s)+"</span>";
      e.onclick=()=>{const mudou=$("#ssid").value!=x.n;$("#ssid").value=x.n;d.innerHTML="";
        b.textContent="Procurar redes próximas";if(mudou){$("#senha").value="";$("#senha").focus();}};
      d.appendChild(e);
    });
    b.textContent=l.length?l.length+" redes encontradas, toque em uma para escolher":"Nenhuma rede encontrada, tente de novo";
  }).catch(()=>b.textContent="Erro ao procurar, tente de novo");
}
function preparar(){
  const n=$("#cidade").value.trim();
  $("#slug").value=n.normalize("NFD").replace(/[̀-ͯ]/g,"").toLowerCase().replace(/[^a-z0-9]+/g,"-").replace(/^-|-$/g,"");
  return true;
}
</script></body></html>)HTML";

const char PAGINA_SALVO[] PROGMEM = R"HTML(<!DOCTYPE html><html lang="pt-BR"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Salvo</title>
<style>body{font-family:system-ui,sans-serif;background:#f3f4f6;padding:24px;color:#1f2937}
div{max-width:480px;margin:auto;background:#fff;border-radius:12px;padding:18px;box-shadow:0 1px 3px rgba(0,0,0,.08)}</style>
</head><body><div><h2>Configuração salva ✔</h2>
<p>A placa está reiniciando.</p>
<p>Se a conexão com a rede der certo, as luzes passam a mostrar o clima em cerca de 30 segundos
(depois do teste de cores).</p>
<p>Se não conseguir conectar, a rede <b>MonitorClima</b> volta a aparecer em cerca de 1 minuto
para você corrigir.</p></div></body></html>)HTML";

void enviarPagina() {
  server.send(200, "text/html; charset=utf-8", PAGINA);
}

void apiConfig() {
  JsonDocument d;
  d["ssid"] = cfg.ssid;
  d["cidade"] = cfg.cidade;  d["uf"] = cfg.uf;
  d["lat"] = cfg.lat;  d["lon"] = cfg.lon;  d["geocode"] = cfg.geocode;  d["pendente"] = cfg.cidadePendente;
  d["chPos"] = cfg.chuvaPossivel;  d["chProv"] = cfg.chuvaProvavel;
  d["frio"] = cfg.frio;  d["calor"] = cfg.calor;  d["frioExt"] = cfg.frioExt;  d["calorExt"] = cfg.calorExt;
  d["intervalo"] = cfg.intervaloMin;  d["horasPrev"] = cfg.horasPrev;
  d["brilho"] = cfg.brilho;  d["brilhoNoite"] = cfg.brilhoNoite;
  d["noiteIni"] = cfg.noiteIni;  d["noiteFim"] = cfg.noiteFim;
  String s; serializeJson(d, s);
  server.send(200, "application/json", s);
}

void apiStatus() {
  JsonDocument d;
  d["conectado"] = conectado();
  d["rede"] = cfg.ssid;
  d["ip"] = conectado() ? WiFi.localIP().toString() : String("-");
  d["portal"] = portalAtivo;
  d["ap"] = nomeAP;
  d["ultima"] = txtUltima;
  d["erroCidade"] = txtCidadeErro;
  d["cidade"] = cfg.cidade + "/" + cfg.uf;
  d["horasPrev"] = cfg.horasPrev;

  JsonObject luz = d["luzes"].to<JsonObject>();
  luz["prev"]   = chaveEstado(estadoPrevisao);
  luz["chuva"]  = chaveEstado(alertaChuva);
  luz["temp"]   = chaveEstado(alertaTemp);
  luz["avisos"] = chaveEstado(estadoAvisos);

  JsonObject p = d["prev"].to<JsonObject>();
  p["ok"] = painel.ok;
  if (painel.ok) {
    p["hora"] = painel.hora;
    p["t"] = painel.tAgora;  p["sens"] = painel.sensacao;  p["umid"] = painel.umid;  p["cod"] = painel.codAgora;
    p["tMin"] = painel.tMin; p["tMax"] = painel.tMax;      p["prob"] = painel.prob;
    JsonArray dias = p["dias"].to<JsonArray>();
    for (int i = 0; i < 2; i++) {
      JsonArray x = dias.add<JsonArray>();
      x.add(painel.dia[i].tMin); x.add(painel.dia[i].tMax); x.add(painel.dia[i].prob); x.add(painel.dia[i].cod);
    }
    JsonArray hs = p["horas"].to<JsonArray>();
    for (int i = 0; i < painel.nHoras; i++) {
      JsonArray x = hs.add<JsonArray>();
      x.add(painel.horas[i].h); x.add(painel.horas[i].t); x.add(painel.horas[i].p); x.add(painel.horas[i].c);
    }
  }

  JsonObject a = d["inmet"].to<JsonObject>();
  a["ok"] = avisosOk;
  JsonArray l = a["lista"].to<JsonArray>();
  for (int i = 0; i < nAvisos; i++) {
    JsonObject o = l.add<JsonObject>();
    o["d"] = avisos[i].desc;  o["s"] = avisos[i].sev;
    o["i"] = avisos[i].ini;   o["f"] = avisos[i].fim;
    o["sit"] = avisos[i].sit;
    o["cor"] = chaveEstado(avisos[i].cor);
    o["conta"] = avisos[i].conta;
  }
  String s; serializeJson(d, s);
  server.send(200, "application/json", s);
}

void apiRedes() {
  int n = WiFi.scanNetworks();
  JsonDocument d;
  JsonArray a = d.to<JsonArray>();
  for (int i = 0; i < n; i++) {          // vem ordenado do sinal mais forte para o mais fraco
    String nome = WiFi.SSID(i);
    if (!nome.length()) continue;
    bool repetida = false;
    for (JsonObject v : a) if (nome == v["n"].as<const char*>()) { repetida = true; break; }
    if (repetida) continue;
    JsonObject o = a.add<JsonObject>();
    o["n"] = nome;
    o["s"] = WiFi.RSSI(i);
    o["o"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
  }
  WiFi.scanDelete();
  String s; serializeJson(d, s);
  server.send(200, "application/json", s);
}

int argInt(const char* nome, int atual, int mn, int mx) {
  if (!server.hasArg(nome) || server.arg(nome) == "") return atual;
  return constrain(server.arg(nome).toInt(), mn, mx);
}
float argFloat(const char* nome, float atual, float mn, float mx) {
  if (!server.hasArg(nome) || server.arg(nome) == "") return atual;
  return constrain(server.arg(nome).toFloat(), mn, mx);
}

void salvar() {
  String novoSsid = server.arg("ssid");
  novoSsid.trim();
  String novaSenha = server.arg("senha");
  if (novoSsid.length()) {
    if (novoSsid != cfg.ssid) cfg.senha = novaSenha;          // rede nova: usa o que foi digitado
    else if (novaSenha.length()) cfg.senha = novaSenha;       // mesma rede: só troca se digitou
    cfg.ssid = novoSsid;
  }

  String novaCidade = server.arg("cidade");
  novaCidade.trim();
  String novaUf = server.arg("uf");
  if (novaCidade.length() && (novaCidade != cfg.cidade || novaUf != cfg.uf)) {
    cfg.cidade = novaCidade;
    cfg.uf = novaUf;
    cfg.slug = server.arg("slug");
    cfg.cidadePendente = true;
  }

  cfg.chuvaPossivel = argInt("chPos", cfg.chuvaPossivel, 1, 100);
  cfg.chuvaProvavel = argInt("chProv", cfg.chuvaProvavel, 1, 100);
  cfg.frio          = argFloat("frio", cfg.frio, -20, 45);
  cfg.calor         = argFloat("calor", cfg.calor, -20, 50);
  cfg.frioExt       = argFloat("frioExt", cfg.frioExt, -30, 45);
  cfg.calorExt      = argFloat("calorExt", cfg.calorExt, -20, 55);
  cfg.intervaloMin  = argInt("intervalo", cfg.intervaloMin, 5, 120);
  cfg.horasPrev     = argInt("horasPrev", cfg.horasPrev, 1, 12);
  cfg.brilho        = argInt("brilho", cfg.brilho, 10, 100);
  cfg.brilhoNoite   = argInt("brilhoNoite", cfg.brilhoNoite, 0, 100);
  cfg.noiteIni      = argInt("noiteIni", cfg.noiteIni, 0, 23);
  cfg.noiteFim      = argInt("noiteFim", cfg.noiteFim, 0, 23);

  salvarConfig();
  Serial.println("Configuração salva pelo portal. Reiniciando...");
  server.send(200, "text/html; charset=utf-8", PAGINA_SALVO);
  reiniciarEm = millis() + 2000;
}

void restaurarPadrao() {
  prefs.begin("monitor", false);
  prefs.clear();
  prefs.end();
  Serial.println("Configurações apagadas. Reiniciando com os padrões...");
  server.send(200, "text/html; charset=utf-8", PAGINA_SALVO);
  reiniciarEm = millis() + 2000;
}

// Qualquer endereço desconhecido (detecção de "portal cativo" do celular) -> página principal
void naoEncontrado() {
  if (portalAtivo && server.hostHeader() != WiFi.softAPIP().toString()) {
    server.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
    server.send(302, "text/plain", "");
    return;
  }
  enviarPagina();
}

void iniciarServidor() {
  server.on("/", HTTP_GET, enviarPagina);
  server.on("/api/config", HTTP_GET, apiConfig);
  server.on("/api/status", HTTP_GET, apiStatus);
  server.on("/api/redes", HTTP_GET, apiRedes);
  server.on("/salvar", HTTP_POST, salvar);
  server.on("/padrao", HTTP_POST, restaurarPadrao);
  server.onNotFound(naoEncontrado);
  server.begin();
}

void abrirPortal(bool porFalha) {
  if (portalAtivo) { portalInicio = millis(); return; }
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(nomeAP.c_str(), AP_SENHA);
  delay(100);
  dns.start(53, "*", WiFi.softAPIP());
  portalAtivo = true;
  portalPorFalha = porFalha;
  portalInicio = millis();
  Serial.printf("\n*** MODO CONFIGURAÇÃO: conecte na rede \"%s\" (senha: %s) e abra http://%s ***\n",
                nomeAP.c_str(), AP_SENHA, WiFi.softAPIP().toString().c_str());
}

void fecharPortal() {
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  portalAtivo = false;
  Serial.println("Modo configuração encerrado.");
}

void cuidarPortal() {
  if (!portalAtivo) return;
  dns.processNextRequest();
  bool ninguemNoPortal = WiFi.softAPgetStationNum() == 0;
  if (portalPorFalha) {
    if (conectado() && ninguemNoPortal) fecharPortal();          // a rede voltou
  } else {
    if (millis() - portalInicio > PORTAL_BOTAO_MS && ninguemNoPortal) fecharPortal();
  }
}

// ---------- Atualização do programa pelo Wi-Fi (OTA) ----------
bool otaIniciado = false;

void iniciarOTA() {
  if (otaIniciado) return;
  if (!OTA_SENHA[0]) {   // sem senha definida em segredos.h, não abre a porta de atualização
    Serial.println("Atualização pelo Wi-Fi desativada (defina SEGREDO_OTA_SENHA em segredos.h)");
    return;
  }
  ArduinoOTA.setHostname(NOME_MDNS);
  ArduinoOTA.setPassword(OTA_SENHA);
  ArduinoOTA.setMdnsEnabled(false);   // o mDNS já é cuidado pelo programa (monitorclima.local)

  ArduinoOTA.onStart([]() {
    Serial.println("\n*** Atualização do programa pelo Wi-Fi iniciada — não desligue ***");
    dutyAtual = 255;
    acender(MOD_PREVISAO, 0, 1, 0);
    acender(MOD_AVISOS, 0, 1, 0);
  });
  ArduinoOTA.onProgress([](unsigned int feito, unsigned int total) {
    static int ultimoPct = -1;
    int pct = total ? (feito * 100 / total) : 0;
    bool fase = (millis() / 150) % 2;
    acender(MOD_PREVISAO, 0, 1, fase);
    acender(MOD_AVISOS, 0, 1, fase);
    if (pct / 10 != ultimoPct / 10) { Serial.printf("  OTA: %d%%\n", pct); ultimoPct = pct; }
  });
  ArduinoOTA.onEnd([]() {
    Serial.println("*** Atualização concluída. Reiniciando... ***");
  });
  ArduinoOTA.onError([](ota_error_t erro) {
    Serial.printf("*** Erro na atualização pelo Wi-Fi (código %u). O programa atual continua. ***\n", erro);
  });
  ArduinoOTA.begin();
  otaIniciado = true;
  Serial.println("Atualização pelo Wi-Fi pronta (porta 3232).");
}

// ---------- Conexão Wi-Fi (sem travar o programa) ----------
void aoConectar() {
  Serial.printf("\nConectado a \"%s\"! IP: %s  ->  http://%s.local\n",
                cfg.ssid.c_str(), WiFi.localIP().toString().c_str(), NOME_MDNS);
  configTzTime("<-03>3", "pool.ntp.org", "time.google.com");   // hora de Brasília
  struct tm tmp;
  getLocalTime(&tmp, 10000);
  MDNS.end();
  if (MDNS.begin(NOME_MDNS)) MDNS.addService("http", "tcp", 80);
  iniciarOTA();
  falhasWiFi = 0;
}

unsigned long proximaBusca = 0;
unsigned long proximaTentativaCidade = 0;

void cuidarWiFi() {
  if (conectado()) {
    if (!estavaConectado) {
      estavaConectado = true;
      tentandoWiFi = false;
      aoConectar();
      proximaBusca = millis();
      proximaTentativaCidade = millis();
    }
    return;
  }
  if (estavaConectado) {
    estavaConectado = false;
    Serial.println("Conexão Wi-Fi perdida.");
  }

  if (cfg.ssid.length() == 0) { if (!portalAtivo) abrirPortal(true); return; }

  // Com alguém usando o portal, não tenta conectar (a tentativa atrapalha a rede de configuração)
  if (portalAtivo && WiFi.softAPgetStationNum() > 0) {
    if (tentandoWiFi) { WiFi.disconnect(false, false); tentandoWiFi = false; }
    return;
  }

  if (tentandoWiFi && millis() - inicioTentativa < TENTATIVA_WIFI_MS) return;

  if (tentandoWiFi) {
    falhasWiFi++;
    Serial.printf("\nNão conectou em \"%s\" (tentativa %d).\n", cfg.ssid.c_str(), falhasWiFi);
    if (falhasWiFi >= FALHAS_PARA_PORTAL && !portalAtivo) abrirPortal(true);
  }
  Serial.printf("Conectando a \"%s\"...\n", cfg.ssid.c_str());
  WiFi.begin(cfg.ssid.c_str(), cfg.senha.c_str());
  tentandoWiFi = true;
  inicioTentativa = millis();
}

// ---------- Botão BOOT: segurar 3 s abre o portal ----------
void verificarBotao() {
  static unsigned long apertadoDesde = 0;
  static bool jaAbriu = false;
  if (digitalRead(PINO_BOOT) == LOW) {
    if (!apertadoDesde) apertadoDesde = millis();
    if (!jaAbriu && millis() - apertadoDesde >= 3000) {
      jaAbriu = true;
      abrirPortal(false);
    }
  } else {
    apertadoDesde = 0;
    jaAbriu = false;
  }
}

// ---------- Programa principal ----------
void setup() {
  Serial.begin(115200);
  pinMode(PINO_BOOT, INPUT_PULLUP);
  carregarConfig();
  iniciarSemaforo(MOD_PREVISAO);
  iniciarSemaforo(MOD_AVISOS);
  dutyAtual = cfg.brilho * 255 / 100;
  testeLuzes();

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);   // lido direto do chip (WiFi.macAddress pode vir zerado aqui)
  char nome[24];
  snprintf(nome, sizeof(nome), "MonitorClima-%02X%02X", mac[4], mac[5]);
  nomeAP = nome;

  iniciarServidor();
  Serial.printf("Cidade: %s/%s (IBGE %s)\n", cfg.cidade.c_str(), cfg.uf.c_str(), cfg.geocode.c_str());
}

void loop() {
  if (otaIniciado) ArduinoOTA.handle();
  server.handleClient();
  cuidarPortal();
  verificarBotao();
  cuidarWiFi();

  if (reiniciarEm && (long)(millis() - reiniciarEm) >= 0) ESP.restart();

  if (conectado() && !reiniciarEm) {
    if (cfg.cidadePendente && (long)(millis() - proximaTentativaCidade) >= 0) {
      if (resolverCidade()) proximaBusca = millis();
      else proximaTentativaCidade = millis() + RETENTATIVA_MS;
    }
    if ((long)(millis() - proximaBusca) >= 0) {
      bool ok = atualizar();
      proximaBusca = millis() + (ok ? cfg.intervaloMin * 60UL * 1000UL : RETENTATIVA_MS);
    }
  }

  atualizarLuzes();
  delay(5);
}
