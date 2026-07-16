/* ============================================================
   ScoreboardSync — Servidor do Overlay (Ponte UDP -> WebSocket)
   Roda no computador da transmissao (o mesmo que roda o OBS)
   Copa Cearense de Basquete — Eng. Telecomunicacoes UFC

   O QUE FAZ:
   - Escuta os pacotes UDP enviados pelo ESP32 do controle
   - Repassa cada comando via WebSocket para a pagina do overlay
   - A pagina (overlay_24s.html) e adicionada no OBS como Browser Source

   COMO RODAR:
   1. Instale o Node.js: https://nodejs.org (versao LTS)
   2. Abra o terminal na pasta deste arquivo
   3. Rode uma vez:   npm install ws
   4. Inicie:         node scoreboardsync_servidor_overlay.js
   5. Deixe o terminal aberto durante toda a transmissao

   IMPORTANTE:
   - Anote o IP deste PC (ipconfig no Windows) e coloque no
     firmware do ESP32 (variavel PC_OVERLAY_IP).
   - Libere as portas no firewall se pedir.
   ============================================================ */

const dgram = require('dgram');
const WebSocket = require('ws');

// ---------- CONFIGURACAO ----------
const UDP_PORT = 4210;   // Deve ser igual ao PC_OVERLAY_PORT no ESP32
const WS_PORT  = 8080;   // Porta do WebSocket (o overlay conecta aqui)

// ---------- SERVIDOR WEBSOCKET ----------
const wss = new WebSocket.Server({ port: WS_PORT });
let clientes = [];

wss.on('connection', (ws) => {
  clientes.push(ws);
  console.log(`[WS] Overlay conectado. Total: ${clientes.length}`);

  // Envia estado inicial ao overlay que acabou de conectar
  ws.send(JSON.stringify({ cmd: 'HELLO', valor: 24 }));

  ws.on('close', () => {
    clientes = clientes.filter((c) => c !== ws);
    console.log(`[WS] Overlay desconectado. Total: ${clientes.length}`);
  });

  ws.on('error', (err) => {
    console.log('[WS] Erro:', err.message);
  });
});

console.log(`[WS] Servidor WebSocket ouvindo na porta ${WS_PORT}`);

// ---------- SERVIDOR UDP ----------
const udpServer = dgram.createSocket('udp4');

udpServer.on('message', (msg, rinfo) => {
  const texto = msg.toString();
  console.log(`[UDP] ${rinfo.address} -> ${texto}`);

  // Repassa a mensagem para todos os overlays conectados
  let entregues = 0;
  clientes.forEach((ws) => {
    if (ws.readyState === WebSocket.OPEN) {
      ws.send(texto);
      entregues++;
    }
  });

  if (entregues === 0) {
    console.log('   (nenhum overlay conectado — abra a pagina no OBS)');
  }
});

udpServer.on('listening', () => {
  const addr = udpServer.address();
  console.log(`[UDP] Escutando o ESP32 na porta ${addr.port}`);
  console.log('-------------------------------------------');
  console.log('Servidor pronto. Deixe esta janela aberta.');
  console.log('Aguardando comandos do controle ESP32...');
  console.log('-------------------------------------------');
});

udpServer.on('error', (err) => {
  console.log('[UDP] Erro:', err.message);
  udpServer.close();
});

udpServer.bind(UDP_PORT);

// ---------- ENCERRAMENTO LIMPO ----------
process.on('SIGINT', () => {
  console.log('\nEncerrando servidor...');
  udpServer.close();
  wss.close();
  process.exit(0);
});
