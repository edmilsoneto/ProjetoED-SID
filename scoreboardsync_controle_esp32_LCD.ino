/* ============================================================
   ScoreboardSync — Controle do Placar de 24 Segundos
   ESP32 conta o tempo e transmite ao overlay (relogio mestre)
   Copa Cearense de Basquete — Eng. Telecomunicacoes UFC

   DOIS MODOS (troca segurando o PAUSE por 3 segundos):
   - MANUAL: Wi-Fi desligado. Liga na hora. So RF pro placar fisico.
   - AUTO:   Conecta ao Wi-Fi em segundo plano e envia ao overlay.
             Mostra na tela: Conectando / Conectado / Sem rede.
   Em qualquer modo, o botao SEMPRE dispara o RF pro placar fisico.

   BATERIA: segurar o START por 3s mostra a %. O valor e uma media
   movel (suavizada) arredondada em passos de 5% para ficar estavel.
   ============================================================ */

#include <RCSwitch.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <LiquidCrystal.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>

// ---------- CONFIGURACAO DE REDE ----------
const char* WIFI_SSID     = "MOB- OLIVEIRA";
const char* WIFI_PASSWORD = "netolucas0125";
const char* PC_OVERLAY_IP = "192.168.18.130";   // IP do PC (rode ipconfig)
const int   PC_OVERLAY_PORT = 4210;

// Modo em que o controle liga: true = AUTO, false = MANUAL
#define MODO_INICIAL_AUTO   true

// ---------- PINOS ----------
#define PINO_TX_RF   4
#define BTN_24       27
#define BTN_14       26
#define BTN_START    25
#define BTN_PAUSE    33

// ---------- PINOS DO LCD 16x02 (modo 4-bit) ----------
#define LCD_RS  13
#define LCD_E   14
#define LCD_D4  5
#define LCD_D5  32
#define LCD_D6  18
#define LCD_D7  19
LiquidCrystal lcd(LCD_RS, LCD_E, LCD_D4, LCD_D5, LCD_D6, LCD_D7);

// ---------- PINOS DO POTENCIOMETRO DIGITAL X9C103S ----------
#define POT_CS   21   // Chip Select (ativa o chip, ativo em LOW)
#define POT_UD   22   // Up/Down (direcao: HIGH sobe, LOW desce)
#define POT_INC  23   // Increment (cada borda de descida = 1 passo)

// Posicao do cursor: 0 (mais escuro) a 99 (mais claro/apagado).
// Valor 5 foi o testado e aprovado no ginasio.
#define CONTRASTE_INICIAL  5

// ---------- MEDICAO DA BATERIA (18650 via divisor de tensao) ----------
#define BATT_PIN      34     // GPIO34 = entrada analogica (ADC1, so leitura)
#define BATT_DIVISOR  2.0    // divisor 220/220 -> multiplica a leitura por 2
// Ajuste fino: corrige a tolerancia dos resistores. Se com o LED azul
// (cheia) a % nao chegar em 100%, aumente um pouco (ex: 1.05, 1.08...).
#define BATT_AJUSTE   1.10

// ---------- AVISO DE BATERIA FRACA ----------
#define BATT_FRACA    20    // % que dispara o aviso
#define BATT_CRITICA  10    // % que dispara o aviso urgente (mais frequente)
unsigned long ultimoAvisoBatt = 0;


// ---------- CODIGOS RF 433 MHz ----------
const unsigned long CODIGO_24    = 5592371;
const unsigned long CODIGO_14    = 5592372;
const unsigned long CODIGO_START = 5592373;
const unsigned long CODIGO_PAUSE = 5592374;

const int RF_BITS   = 24;
const int RF_PULSE  = 350;
const int RF_REPEAT = 10;

// ---------- OBJETOS ----------
RCSwitch mySwitch = RCSwitch();
WiFiUDP udp;

// ---------- CONFIG POR NAVEGADOR ----------
WebServer server(80);
DNSServer dns;
Preferences prefs;
String cfgSsid, cfgPass, cfgIp;   // rede/senha/IP salvos (ou os padroes)
bool emConfig = false;            // true = no modo de configuracao Wi-Fi

// ---------- ESTADO DO CRONOMETRO ----------
float tempoRestante = 24.0;      // segundos
bool  rodando = false;
unsigned long ultimoTick = 0;    // controle de contagem
unsigned long ultimoEnvio = 0;   // controle de transmissao ao overlay

// ---------- ESTADO DO MODO ----------
bool modoAuto = MODO_INICIAL_AUTO;
unsigned long inicioConexao = 0;   // quando o modo AUTO comecou a tentar

// ---------- SEGURAR BOTAO 3s (Pause=modo, Start=bateria) ----------
unsigned long pauseInicio = 0;
bool modoAcionado = false;
unsigned long startInicio = 0;
bool bateriaAcionada = false;

// ---------- DEBOUNCE ----------
unsigned long ultimoDebounce[4] = {0, 0, 0, 0};
const unsigned long DEBOUNCE_MS = 200;

// ---------- CONTROLE DO LCD (so redesenha quando muda) ----------
int  ultimoValorLCD    = -1;
bool ultimoRodandoLCD  = true;
int  ultimoEstadoL1    = -1;

// ---------- BANNER TEMPORARIO NA LINHA DE BAIXO ----------
// 0 = nenhum (mostra status) | 1 = modo/conexao | 2 = bateria
int bannerTipo = 0;
unsigned long bannerHide = 0;    // instante de esconder (0 = ainda nao agendado)
int bateriaExibicao = 0;         // valor da bateria travado durante a exibicao

// ---------- SUAVIZACAO DA BATERIA (media movel no tempo) ----------
float battVsuave = -1.0;             // tensao suavizada (-1 = ainda nao iniciada)
unsigned long ultimaAmostraBatt = 0; // controle da amostragem de fundo

// ============================================================
void setup() {
  Serial.begin(115200);
  Serial.setTimeout(50);
  delay(500);
  Serial.println();
  Serial.println("=== ScoreboardSync — Controle 24s ===");

  // Contraste via potenciometro digital X9C103S (roda uma vez)
  pinMode(POT_CS,  OUTPUT);
  pinMode(POT_UD,  OUTPUT);
  pinMode(POT_INC, OUTPUT);
  digitalWrite(POT_CS,  HIGH);
  digitalWrite(POT_INC, HIGH);
  ajustarContraste(CONTRASTE_INICIAL);
  Serial.println("Contraste do LCD ajustado.");

  lcd.begin(16, 2);
  lcd.clear();
  lcd.setCursor(4, 0);
  lcd.print("Ola CCB");
  lcd.setCursor(1, 1);
  lcd.print("Copa Cearense");
  Serial.println("LCD 16x02 iniciado.");
  delay(2000);

  mySwitch.enableTransmit(PINO_TX_RF);
  mySwitch.setProtocol(1);
  mySwitch.setPulseLength(RF_PULSE);
  mySwitch.setRepeatTransmit(RF_REPEAT);
  Serial.println("Transmissor RF 433 MHz pronto.");

  pinMode(BTN_24,    INPUT_PULLUP);
  pinMode(BTN_14,    INPUT_PULLUP);
  pinMode(BTN_START, INPUT_PULLUP);
  pinMode(BTN_PAUSE, INPUT_PULLUP);
  pinMode(BATT_PIN,  INPUT);
  Serial.println("Botoes configurados (GPIO 27, 26, 25, 33).");

  // Carrega rede/senha/IP salvos (ou usa os padroes do topo do codigo)
  carregarConfig();

  // Segurar START + PAUSE ao ligar -> configuracao Wi-Fi pelo navegador
  if (digitalRead(BTN_START) == LOW && digitalRead(BTN_PAUSE) == LOW) {
    iniciarConfig();
    return;   // fica so no modo config; o loop cuida do resto
  }

  // Primeira leitura da bateria pra ja iniciar a media
  battVsuave = lerTensaoBruta();

  // Entra no modo inicial (nao trava esperando Wi-Fi)
  if (modoAuto) entrarModoAuto();
  else          entrarModoManual();

  ultimoTick = millis();
  Serial.println("Sistema pronto. Aguardando comandos...");
  Serial.println("-------------------------------------");
}

// ============================================================
void loop() {
  // Modo de configuracao Wi-Fi: so atende o navegador
  if (emConfig) {
    dns.processNextRequest();
    server.handleClient();
    return;
  }

  // 1. Botoes de tempo — sempre ativos
  if (botaoPressionado(BTN_24, 0)) acionar24();
  if (botaoPressionado(BTN_14, 1)) acionar14();

  // 2. Start: toque = start; segurar 3s = ver bateria
  bool startLow = (digitalRead(BTN_START) == LOW);
  if (startLow) {
    if (startInicio == 0) {          // acabou de apertar -> start normal
      startInicio = millis();
      acionarStart();
    }
    if (!bateriaAcionada && (millis() - startInicio >= 3000)) {
      mostrarBateria();              // segurou 3s -> banner de bateria
      bateriaAcionada = true;
    }
  } else {
    startInicio = 0;
    bateriaAcionada = false;
  }

  // 3. Pause: pressao curta = pausar; segurar 3s = trocar de modo
  bool pauseLow = (digitalRead(BTN_PAUSE) == LOW);
  if (pauseLow) {
    if (pauseInicio == 0) {          // acabou de apertar -> pausa normal
      pauseInicio = millis();
      acionarPause();
    }
    if (!modoAcionado && (millis() - pauseInicio >= 3000)) {
      alternarModo();               // segurou 3s -> troca de modo
      modoAcionado = true;
    }
  } else {
    pauseInicio = 0;
    modoAcionado = false;
  }

  // 4. Conta o tempo internamente
  atualizarCronometro();

  // 5. Mostra no LCD (so redesenha o que mudou)
  atualizarLCD();

  // 6. Envia o estado ao overlay a cada 100 ms (so no modo AUTO)
  if (millis() - ultimoEnvio >= 100) {
    ultimoEnvio = millis();
    enviarEstado();
  }

  // 7. No modo AUTO, insiste na conexao se ela nao subir
  if (modoAuto && WiFi.status() != WL_CONNECTED) {
    static unsigned long ultimaTentativa = 0;
    if (millis() - ultimaTentativa > 10000) {
      ultimaTentativa = millis();
      WiFi.begin(cfgSsid.c_str(), cfgPass.c_str());
    }
  }

  // 8. Amostra a bateria em segundo plano e suaviza (media movel).
  //    Le baixinho a cada 1s e mistura na media -> valor estavel.
  if (millis() - ultimaAmostraBatt > 1000) {
    ultimaAmostraBatt = millis();
    float v = lerTensaoBruta();
    if (battVsuave < 0) battVsuave = v;
    else                battVsuave = battVsuave * 0.8 + v * 0.2;

    // Aviso de bateria fraca: pisca na linha de baixo de tempos em tempos.
    // Abaixo de BATT_CRITICA, avisa com mais frequencia.
    int pct = bateriaPct();
    unsigned long intervalo = (pct <= BATT_CRITICA) ? 6000 : 15000;
    if (pct <= BATT_FRACA && bannerTipo == 0
        && (millis() - ultimoAvisoBatt > intervalo)) {
      ultimoAvisoBatt = millis();
      bannerTipo = 3;                 // banner de aviso de bateria
      bannerHide = millis() + 3000;   // mostra por 3s
      ultimoEstadoL1 = -99;
    }
  }

  // 9. Ajuste fino do contraste pelo Monitor Serial (0-99 e Enter)
  if (Serial.available()) {
    String linha = Serial.readStringUntil('\n');
    linha.trim();
    if (linha.length() > 0) {
      int v = linha.toInt();
      if (v >= 0 && v <= 99) {
        ajustarContraste(v);
        Serial.print(">> Contraste = ");
        Serial.println(v);
      }
    }
  }
}

// ============================================================
//   MODOS (MANUAL / AUTO)
// ============================================================
void entrarModoAuto() {
  modoAuto = true;
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(cfgSsid.c_str(), cfgPass.c_str());
  inicioConexao = millis();
  Serial.println(">> MODO: AUTO (conectando em segundo plano)");
}

void entrarModoManual() {
  modoAuto = false;
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  Serial.println(">> MODO: MANUAL (Wi-Fi desligado)");
}

void alternarModo() {
  if (modoAuto) entrarModoManual();
  else          entrarModoAuto();

  // Acende o banner de modo na linha de baixo.
  // MANUAL: some em 5s. AUTO: some 5s depois de conectar.
  bannerTipo = 1;
  bannerHide = modoAuto ? 0 : (millis() + 5000);
  ultimoEstadoL1 = -99;   // forca o redesenho da linha de baixo
}

// Controla quando o banner (modo ou bateria) deve sumir
void gerenciarBanner() {
  if (bannerTipo == 0) return;

  // Banner de MODO em AUTO: so agenda o "sumir" quando conectar
  if (bannerTipo == 1 && bannerHide == 0) {
    if (WiFi.status() == WL_CONNECTED) {
      bannerHide = millis() + 5000;              // conectou -> some em 5s
    } else if (millis() - inicioConexao > 20000) {
      bannerHide = millis() + 5000;              // desistiu -> mostra e some
    }
  }

  if (bannerHide != 0 && millis() >= bannerHide) {
    bannerTipo = 0;
    ultimoEstadoL1 = -99;         // forca voltar pro status normal
  }
}

// Codigo do que aparece na linha de baixo do LCD:
// 0 = MANUAL | 1 = AUTO conectando | 2 = AUTO conectado | 3 = AUTO sem rede
int estadoLinha1() {
  if (!modoAuto) return 0;
  if (WiFi.status() == WL_CONNECTED) return 2;
  if (millis() - inicioConexao > 15000) return 3;
  return 1;
}

// ============================================================
//   CONFIGURACAO POR NAVEGADOR (portal Wi-Fi)
// ============================================================
void carregarConfig() {
  prefs.begin("scoreboard", true);               // so leitura
  cfgSsid = prefs.getString("ssid", WIFI_SSID);  // default = valor do topo
  cfgPass = prefs.getString("pass", WIFI_PASSWORD);
  cfgIp   = prefs.getString("pcip", PC_OVERLAY_IP);
  prefs.end();
  Serial.println("Config: rede=" + cfgSsid + "  IP=" + cfgIp);
}

void salvarConfig(String ssid, String pass, String ip) {
  prefs.begin("scoreboard", false);              // leitura/escrita
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  prefs.putString("pcip", ip);
  prefs.end();
}

void handleRoot() {
  String opts = "";
  int n = WiFi.scanNetworks();
  for (int i = 0; i < n; i++) {
    opts += "<option value=\"" + WiFi.SSID(i) + "\">" + WiFi.SSID(i) + "</option>";
  }
  String html =
    "<!DOCTYPE html><html><head><meta name=viewport content='width=device-width,initial-scale=1'><meta charset=utf-8>"
    "<style>body{font-family:sans-serif;margin:18px;background:#111;color:#eee}"
    "h2{color:#FF6B00}label{font-size:14px}"
    "input,select{width:100%;padding:9px;margin:6px 0 12px;box-sizing:border-box;border-radius:6px;border:1px solid #444;background:#222;color:#eee}"
    "button{background:#FF6B00;color:#fff;border:0;padding:13px;width:100%;font-size:16px;border-radius:6px}</style>"
    "</head><body><h2>ScoreboardSync</h2><form action='/save' method='post'>"
    "<label>Rede Wi-Fi encontrada</label><select name='ssid'>" + opts + "</select>"
    "<label>Ou digite a rede</label><input name='ssid_manual' placeholder='(opcional)'>"
    "<label>Senha</label><input name='pass' type='password'>"
    "<label>IP do PC (overlay)</label><input name='pcip' value='" + cfgIp + "'>"
    "<button>Salvar e reiniciar</button></form></body></html>";
  server.send(200, "text/html", html);
}

void handleSave() {
  String ssid = server.arg("ssid_manual");
  if (ssid.length() == 0) ssid = server.arg("ssid");
  salvarConfig(ssid, server.arg("pass"), server.arg("pcip"));
  server.send(200, "text/html",
    "<html><body style='font-family:sans-serif;background:#111;color:#eee;text-align:center;padding-top:40px'>"
    "<h2 style='color:#2ECC40'>Salvo!</h2><p>Reiniciando e conectando em " + ssid + "...</p></body></html>");
  delay(1500);
  ESP.restart();
}

void iniciarConfig() {
  emConfig = true;
  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP_STA);                     // AP + STA (pra listar redes)
  WiFi.softAP("Scoreboard");                  // rede aberta pra configurar
  dns.start(53, "*", WiFi.softAPIP());        // captive portal (abre sozinho)
  server.on("/", handleRoot);
  server.on("/save", HTTP_POST, handleSave);
  server.onNotFound(handleRoot);
  server.begin();

  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("MODO CONFIG");
  lcd.setCursor(0, 1); lcd.print("Rede: Scoreboard");
  Serial.println(">> CONFIG: conecte no Wi-Fi 'Scoreboard' e abra 192.168.4.1");
}

// ============================================================
//   BATERIA (18650 via divisor de tensao no GPIO34)
// ============================================================

// Leitura rapida e crua: media de 10 amostras (nao trava o loop)
float lerTensaoBruta() {
  uint32_t soma = 0;
  for (int i = 0; i < 10; i++) soma += analogReadMilliVolts(BATT_PIN);
  float mv = soma / 10.0;
  return (mv * BATT_DIVISOR * BATT_AJUSTE) / 1000.0;
}

// Tensao suavizada (a media movel mantida no loop)
float bateriaTensao() {
  if (battVsuave < 0) battVsuave = lerTensaoBruta();
  return battVsuave;
}

int bateriaPct() {
  float v = bateriaTensao();
  // Mapa aproximado da 18650: 3.30V = 0%  ..  4.20V = 100%
  int pct = (int)((v - 3.30) / (4.20 - 3.30) * 100.0);
  if (pct < 0)   pct = 0;
  if (pct > 100) pct = 100;
  pct = ((pct + 2) / 5) * 5;   // arredonda pro multiplo de 5 mais proximo
  if (pct > 100) pct = 100;
  return pct;
}

// Acende o banner de bateria por 5s, travando o valor suavizado
void mostrarBateria() {
  bannerTipo = 2;
  bannerHide = millis() + 5000;
  bateriaExibicao = bateriaPct();   // trava o valor ja estavel
  ultimoEstadoL1 = -99;
  Serial.print(">> Bateria: ");
  Serial.print(bateriaTensao(), 2);
  Serial.print("V (");
  Serial.print(bateriaExibicao);
  Serial.println("%)");
}

// ============================================================
//   CONTAGEM DO TEMPO
// ============================================================
void atualizarCronometro() {
  unsigned long agora = millis();
  float delta = (agora - ultimoTick) / 1000.0;
  ultimoTick = agora;

  if (rodando && tempoRestante > 0) {
    tempoRestante -= delta;
    if (tempoRestante < 0) tempoRestante = 0;
  }
}

// ============================================================
//   CONTRASTE — POTENCIOMETRO DIGITAL X9C103S
// ============================================================
void ajustarContraste(int posicao) {
  if (posicao < 0)  posicao = 0;
  if (posicao > 99) posicao = 99;

  digitalWrite(POT_CS, LOW);

  digitalWrite(POT_UD, LOW);                 // zera descendo ate o fim
  for (int i = 0; i < 100; i++) {
    digitalWrite(POT_INC, HIGH); delayMicroseconds(5);
    digitalWrite(POT_INC, LOW);  delayMicroseconds(5);
  }

  digitalWrite(POT_UD, HIGH);                // sobe ate a posicao
  for (int i = 0; i < posicao; i++) {
    digitalWrite(POT_INC, HIGH); delayMicroseconds(5);
    digitalWrite(POT_INC, LOW);  delayMicroseconds(5);
  }

  digitalWrite(POT_INC, LOW);                // solta sem gravar na memoria
  digitalWrite(POT_CS, HIGH);
}

// ============================================================
//   ATUALIZACAO DO LCD 16x02
//   Linha 0: tempo | Linha 1: status / banner de modo ou bateria
// ============================================================
void atualizarLCD() {
  gerenciarBanner();

  int valor = (int)ceil(tempoRestante);

  // ---- Linha 0: cronometro ----
  if (valor != ultimoValorLCD || rodando != ultimoRodandoLCD) {
    ultimoValorLCD   = valor;
    ultimoRodandoLCD = rodando;

    lcd.setCursor(0, 0);
    lcd.print("Tempo: ");
    if (valor < 10) lcd.print(" ");
    lcd.print(valor);
    lcd.print(" s   ");
  }

  // ---- Linha 1: banner (modo/bateria) > status normal ----
  if (bannerTipo == 2) {
    int pct = bateriaExibicao;                 // valor travado (nao pisca)
    if (pct != ultimoEstadoL1) {
      ultimoEstadoL1 = pct;
      lcd.setCursor(0, 1);
      lcd.print("Bateria: ");
      if (pct < 100) lcd.print(" ");
      if (pct < 10)  lcd.print(" ");
      lcd.print(pct);
      lcd.print("%   ");
    }
  } else if (bannerTipo == 1) {
    int e1 = estadoLinha1();                   // 0..3 = modo/conexao
    if (e1 != ultimoEstadoL1) {
      ultimoEstadoL1 = e1;
      lcd.setCursor(0, 1);
      switch (e1) {
        case 0: lcd.print("MODO: MANUAL    "); break;
        case 1: lcd.print("AUTO: Conectando"); break;
        case 2: lcd.print("AUTO: Conectado "); break;
        case 3: lcd.print("AUTO: Sem rede  "); break;
      }
    }
  } else if (bannerTipo == 3) {
    int pct = bateriaPct();
    int code = 300 + pct;
    if (code != ultimoEstadoL1) {
      ultimoEstadoL1 = code;
      lcd.setCursor(0, 1);
      if (pct <= BATT_CRITICA) lcd.print("BAT. CRITICA ");
      else                     lcd.print("Bat. fraca:  ");
      if (pct < 10) lcd.print(" ");
      lcd.print(pct);
      lcd.print("%");
    }
  } else {
    int e1 = rodando ? 10 : 11;                // status normal
    if (e1 != ultimoEstadoL1) {
      ultimoEstadoL1 = e1;
      lcd.setCursor(0, 1);
      if (e1 == 10) lcd.print(">> RODANDO      ");
      else          lcd.print("|| PAUSADO      ");
    }
  }
}

// ============================================================
//   ACOES DOS BOTOES
// ============================================================
void acionar24() {
  Serial.println(">> RESET 24");
  mySwitch.send(CODIGO_24, RF_BITS);
  tempoRestante = 24.0;
  rodando = true;
  ultimoTick = millis();
}

void acionar14() {
  Serial.println(">> RESET 14");
  mySwitch.send(CODIGO_14, RF_BITS);
  tempoRestante = 14.0;
  rodando = true;
  ultimoTick = millis();
}

void acionarStart() {
  Serial.println(">> START");
  mySwitch.send(CODIGO_START, RF_BITS);
  rodando = true;
  ultimoTick = millis();
}

void acionarPause() {
  Serial.println(">> PAUSE");
  mySwitch.send(CODIGO_PAUSE, RF_BITS);
  rodando = false;
}

// ============================================================
//   ENVIO DE ESTADO AO OVERLAY (so no modo AUTO e conectado)
// ============================================================
void enviarEstado() {
  if (!modoAuto) return;
  if (WiFi.status() != WL_CONNECTED) return;

  String payload = "{\"tempo\":" + String(tempoRestante, 2)
                 + ",\"rodando\":" + (rodando ? "true" : "false") + "}";

  udp.beginPacket(cfgIp.c_str(), PC_OVERLAY_PORT);
  udp.print(payload);
  udp.endPacket();
}

// ============================================================
//   AUXILIARES
// ============================================================
bool botaoPressionado(int pino, int indice) {
  if (digitalRead(pino) == LOW) {
    if (millis() - ultimoDebounce[indice] > DEBOUNCE_MS) {
      ultimoDebounce[indice] = millis();
      return true;
    }
  }
  return false;
}
