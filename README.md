# Monitor de Clima com ESP32 e semáforos de LED

Um ESP32 com dois módulos semáforo (vermelho, amarelo e verde) que mostram, de longe:

- **Módulo 1: previsão do tempo** para agora e as próximas horas (chuva e temperatura), com dados do [Open-Meteo](https://open-meteo.com/).
- **Módulo 2: avisos meteorológicos oficiais do INMET** para a sua cidade, os mesmos repassados à Defesa Civil.

Tudo é configurado pelo celular, num portal Wi-Fi da própria placa, sem precisar do Arduino IDE.
O portal também mostra os dados reais: temperatura agora, mínima e máxima do dia, chance de chuva hora a hora e os avisos do INMET em vigor, com a cor que cada um acende.

> Funciona para qualquer município do Brasil. Os avisos vêm do INMET e a cidade é localizada pelo IBGE.

<table align="center"><tr>
<td align="center" valign="top">
  <img src="docs/montagem.jpg" alt="Caixa preta com os dois semáforos de LED montados lado a lado, um com o verde aceso e outro com o vermelho aceso" width="330">
  <br><sub>Esquerda: módulo 2 (avisos do INMET), verde, sem avisos.<br>Direita: módulo 1 (previsão), vermelho, chuva prevista.</sub>
</td>
<td align="center" valign="top">
  <img src="docs/portal.png" alt="Painel do portal: estado das luzes, temperatura agora, mínima e máxima, previsão hora a hora e avisos do INMET" width="330">
  <br><sub>Painel do portal (http://monitorclima.local).<br>Rede, IP e cidade trocados por exemplos.</sub>
</td>
</tr></table>

## O que cada luz significa

### Módulo 1: previsão (agora + próximas 3 horas)

Vermelho e amarelo são independentes e podem acender juntos.

| Luz | Significado |
|---|---|
| 🟢 Verde | **Tempo bom**: sem chuva e temperatura confortável. Só acende quando vermelho e amarelo estão apagados. |
| 🔴 Vermelho fixo | **Chuva possível**: chance de 30% ou mais, ou garoa. |
| 🔴 Vermelho piscando lento | **Chuva provável**: chance de 60% ou mais, ou chuva prevista. |
| 🔴 Vermelho piscando rápido | **Trovoada** prevista. |
| 🟡 Amarelo fixo | **Temperatura desconfortável**: abaixo de 14 °C ou acima de 32 °C. |
| 🟡 Amarelo piscando | **Temperatura extrema**: abaixo de 8 °C ou acima de 35 °C. |

Os limites e o número de horas podem ser mudados no portal.

### Módulo 2: avisos oficiais do INMET (agora e próximas 24 horas)

Mostra a cor do aviso mais grave entre os que estão em vigor ou começam nas próximas 24 horas.

| Luz | Significado |
|---|---|
| 🟢 Verde | Nenhum aviso. |
| 🟡 Amarelo | **Perigo Potencial** |
| 🔴 Vermelho | **Perigo** |
| 🔴 Vermelho piscando rápido | **Grande Perigo** |

### Sinais do sistema (nos dois módulos)

| Luzes | Significado |
|---|---|
| Vermelho → amarelo → verde | Teste de cores ao ligar: primeiro o módulo 1, depois o módulo 2. |
| Verde piscando | Conectando ao Wi-Fi. |
| Amarelo e verde alternando | Modo configuração (portal Wi-Fi aberto). |
| Vermelho e amarelo alternando | Erro ao buscar os dados daquele módulo. Tenta de novo em 1 minuto. |
| Amarelo fixo com verde piscando rápido | Atualizando o programa pelo Wi-Fi. Não desligue. |

## Materiais

- 1 placa **ESP32** (testado na ESP-WROOM-32 DevKit de 30 pinos, com conversor USB CP2102).
- 2 módulos **semáforo de LED** com 4 pinos (GND, R, Y, G). Já têm resistores, então ligam direto na placa.
- Fios jumper e um cabo micro-USB **de dados**.
- Fonte USB de 5 V para deixar ligado.

## Ligação

| Módulo | R | Y | G | GND |
|---|---|---|---|---|
| Módulo 1 (previsão) | D25 | D26 | D27 | GND |
| Módulo 2 (avisos INMET) | D32 | D33 | D14 | GND |

Os dois módulos podem dividir o mesmo GND.

## Gravando a placa pela primeira vez

1. Instale o [Arduino IDE 2](https://www.arduino.cc/en/software).
2. Em **Ferramentas → Placa → Gerenciador de placas**, instale **esp32** (Espressif Systems), versão 3.x ou mais nova.
3. Em **Ferramentas → Gerenciar bibliotecas**, instale **ArduinoJson** (Benoit Blanchon), versão 7.
4. Abra `monitor-clima/monitor-clima.ino`.
5. *(Opcional, mas recomendado)* Copie `monitor-clima/segredos.exemplo.h` para `monitor-clima/segredos.h` e preencha:
   - `SEGREDO_OTA_SENHA`: uma senha longa para atualizar o programa pelo Wi-Fi. Sem ela, essa função fica desativada.
   - `SEGREDO_WIFI_SSID` / `SEGREDO_WIFI_PASS`: sua rede, se quiser que a placa já saia conectada. Pode deixar em branco e configurar pelo portal.
   - Cidade padrão (opcional): sem ela, a placa começa com Brasília/DF até você escolher a sua cidade no portal.

   O `segredos.h` está no `.gitignore` e nunca vai para o GitHub.
6. Em **Ferramentas**, escolha:
   - Placa: **ESP32 Dev Module**
   - Partition Scheme: **Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)**. É obrigatório, porque o programa não cabe no esquema padrão.
7. Clique em **Carregar**.

**Se a gravação não começar** (fica em `Connecting.....` ou dá `Wrong boot mode`), segure o botão **BOOT** da placa até a gravação começar.
**Se a porta COM não aparecer**, instale o driver do conversor USB da sua placa ([CP210x](https://www.silabs.com/developers/usb-to-uart-bridge-vcp-drivers) ou CH340).

## Configuração pelo portal

1. Ligue a placa. Se ela não tiver uma rede salva, abre sozinha a rede Wi-Fi **MonitorClima-XXXX** (senha `monitorclima`).
2. Conecte o celular nessa rede. A página de configuração abre sozinha, ou acesse `http://192.168.4.1`.
3. Toque em **Procurar redes próximas**, escolha a sua rede (só 2,4 GHz), digite a senha e informe a cidade e a UF.
4. Toque em **Salvar e reiniciar**.

Depois disso, na mesma rede, o portal fica em **http://monitorclima.local**, ou pelo IP da placa no roteador. Lá você encontra:

- **Painel**: o estado de cada módulo, a temperatura agora, a mínima e a máxima de hoje e amanhã, a previsão hora a hora e os avisos do INMET.
- **Manual**: o que cada luz significa, com os limites atuais.
- **Configurações**: Wi-Fi, cidade, limites de chuva e temperatura, intervalo de atualização e brilho (inclusive um brilho menor à noite).

**Para abrir o portal a qualquer momento**, segure o botão **BOOT** por 3 segundos. O portal fica aberto por 10 minutos.
**Em outra rede**: se a placa não conseguir entrar na rede salva, abre o portal sozinha em cerca de 40 segundos.

## Atualizando o programa pelo Wi-Fi (sem cabo)

A placa precisa ter sido gravada com uma `SEGREDO_OTA_SENHA` definida. No Windows, com o Arduino IDE 2 instalado, rode:

```powershell
.\atualizar-wifi.ps1                # usa monitorclima.local
.\atualizar-wifi.ps1 192.168.0.50   # ou o IP da placa
```

O script compila e envia o programa usando a senha do seu `segredos.h`. Se o envio não responder, libere o `espota.exe` no Firewall do Windows (rede privada).

## Fontes de dados

- **Previsão**: [Open-Meteo](https://open-meteo.com/), gratuita e sem chave. Dados sob licença [CC BY 4.0](https://open-meteo.com/en/license).
- **Avisos**: API pública de avisos do [INMET](https://alertas2.inmet.gov.br/). Não é documentada oficialmente e pode mudar.
- **Município**: [API de localidades do IBGE](https://servicodados.ibge.gov.br/api/docs/localidades) e geocodificação do Open-Meteo.

> ⚠️ Este é um projeto pessoal, sem vínculo com o INMET nem com a Defesa Civil. Não substitui os canais oficiais: para receber alertas por SMS, envie seu CEP para **40199**. Em emergência, ligue **199** (Defesa Civil) ou **193** (Bombeiros).

## Licença

[GPL-3.0](LICENSE). Você pode usar, estudar, modificar e redistribuir. Versões modificadas que forem distribuídas também precisam ter o código aberto, sob a mesma licença.
