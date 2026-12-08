// Modelo do arquivo de senhas.
// 1. Copie este arquivo para "segredos.h", na mesma pasta.
// 2. Preencha os valores abaixo.
// O segredos.h está no .gitignore e não vai para o GitHub.
// Sem o segredos.h o programa também compila: a placa liga direto no modo configuração
// e a atualização pelo Wi-Fi fica desativada.

// Rede Wi-Fi usada enquanto nada foi salvo pelo portal (opcional).
// Pode deixar vazio e configurar tudo pelo portal "MonitorClima-XXXX".
#define SEGREDO_WIFI_SSID ""
#define SEGREDO_WIFI_PASS ""

// Senha da atualização do programa pelo Wi-Fi (OTA, porta 3232).
// Use uma senha longa e aleatória. Vazio = atualização pelo Wi-Fi desativada.
#define SEGREDO_OTA_SENHA ""

// Cidade padrão (opcional). Sem isto, o padrão é Brasília/DF até você trocar pelo portal.
// Código IBGE: https://www.ibge.gov.br/explica/codigos-dos-municipios.php
// #define CIDADE_PADRAO   "São Paulo"
// #define UF_PADRAO       "SP"
// #define SLUG_PADRAO     "sao-paulo"
// #define LAT_PADRAO      -23.5475f
// #define LON_PADRAO      -46.6361f
// #define GEOCODE_PADRAO  "3550308"
