/**
 * Red Alert Display Server
 * Polls pikud-haoref-api and pushes updates to the browser display via WebSocket.
 * Run with: node server.js
 */

const http = require('http');
const fs = require('fs');
const path = require('path');
const { WebSocketServer } = require('ws');
const pikudHaoref = require('pikud-haoref-api');

// ─── Config ────────────────────────────────────────────────────────────────
const PORT = 3000;
const POLL_INTERVAL_MS = 5000; // poll every 5 seconds

// ─── State ─────────────────────────────────────────────────────────────────
let lastAlert = { type: 'none', cities: [] };
let clients = [];

// ─── HTTP Server (serves the display HTML) ─────────────────────────────────
const server = http.createServer((req, res) => {
  if (req.url === '/' || req.url === '/index.html') {
    const filePath = path.join(__dirname, 'display.html');
    fs.readFile(filePath, (err, data) => {
      if (err) { res.writeHead(500); res.end('Error loading display'); return; }
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
      res.end(data);
    });
  } else {
    res.writeHead(404);
    res.end('Not found');
  }
});

// ─── WebSocket Server ───────────────────────────────────────────────────────
const wss = new WebSocketServer({ server });

wss.on('connection', (ws) => {
  console.log('[WS] Client connected');
  clients.push(ws);

  // Send current state immediately on connect
  ws.send(JSON.stringify(lastAlert));

  ws.on('close', () => {
    clients = clients.filter(c => c !== ws);
    console.log('[WS] Client disconnected');
  });
});

function broadcast(data) {
  const msg = JSON.stringify(data);
  clients.forEach(ws => {
    if (ws.readyState === ws.OPEN) ws.send(msg);
  });
}

// ─── Alert Polling ──────────────────────────────────────────────────────────
function poll() {
  pikudHaoref.getActiveAlert((err, alert) => {
    setTimeout(poll, POLL_INTERVAL_MS);

    if (err) {
      console.error('[Poll] Error fetching alert:', err.message || err);
      return;
    }

    // Only broadcast if something changed
    const changed =
      alert.type !== lastAlert.type ||
      JSON.stringify(alert.cities) !== JSON.stringify(lastAlert.cities);

    if (changed) {
      console.log('[Alert] Change detected:', alert);
      lastAlert = alert;
      broadcast(alert);
    }
  });
}

// ─── Start ──────────────────────────────────────────────────────────────────
server.listen(PORT, () => {
  console.log(`\n🚨 Red Alert Display running at http://localhost:${PORT}`);
  console.log(`   Polling every ${POLL_INTERVAL_MS / 1000}s...\n`);
  poll();
});
