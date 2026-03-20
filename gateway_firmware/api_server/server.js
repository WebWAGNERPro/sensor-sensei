'use strict';

const express  = require('express');
const Database = require('better-sqlite3');
const path     = require('path');
const fs       = require('fs');

// ─── Config ───────────────────────────────────────────────────────────────────
const PORT    = process.env.PORT    || 3000;
const API_KEY = process.env.API_KEY || 'changeme';
const DB_PATH = process.env.DB_PATH || path.join(__dirname, 'data', 'measurements.db');

// ─── Base de données ──────────────────────────────────────────────────────────
fs.mkdirSync(path.dirname(DB_PATH), { recursive: true });
const db = new Database(DB_PATH);
db.pragma('journal_mode = WAL');

db.exec(`
  CREATE TABLE IF NOT EXISTS measurements (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    gateway_id  TEXT,
    node_id     INTEGER NOT NULL,
    pm25        REAL    NOT NULL,
    pm10        REAL    NOT NULL,
    battery_pct INTEGER DEFAULT 0,
    rssi        INTEGER DEFAULT 0,
    snr         REAL    DEFAULT 0,
    sequence    INTEGER DEFAULT 0,
    timestamp   INTEGER NOT NULL,
    sent_to_api INTEGER DEFAULT 0,
    received_at INTEGER DEFAULT (unixepoch())
  );
  CREATE INDEX IF NOT EXISTS idx_ts     ON measurements(timestamp);
  CREATE INDEX IF NOT EXISTS idx_node   ON measurements(node_id);
  CREATE INDEX IF NOT EXISTS idx_gw     ON measurements(gateway_id);
`);

// ─── App ──────────────────────────────────────────────────────────────────────
const app = express();
app.use(express.json());

// Auth middleware (routes d'écriture uniquement)
function auth(req, res, next) {
  const key = req.headers['x-api-key'] || req.query.key;
  if (key !== API_KEY) return res.status(401).json({ error: 'Unauthorized' });
  next();
}

// ─── Routes API ───────────────────────────────────────────────────────────────

// POST /api/measurement  ← appelé par l'ESP32
app.post('/api/measurement', auth, (req, res) => {
  const m = req.body;
  if (m.pm25 === undefined || m.pm10 === undefined) {
    return res.status(400).json({ error: 'pm25 and pm10 are required' });
  }
  const stmt = db.prepare(`
    INSERT INTO measurements
      (gateway_id, node_id, pm25, pm10, battery_pct, rssi, snr, sequence, timestamp, sent_to_api)
    VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
  `);
  const info = stmt.run(
    m.gateway_id  || null,
    m.node_id     || 0,
    m.pm25,
    m.pm10,
    m.battery_pct || 0,
    m.rssi        || 0,
    m.snr         || 0,
    m.sequence    || 0,
    m.timestamp   || Math.floor(Date.now() / 1000),
    m.sent_to_api ? 1 : 0
  );
  res.status(201).json({ id: info.lastInsertRowid });
});

// GET /api/history  ← appelé par le dashboard
// Paramètres optionnels : limit, node, from (unix), to (unix)
app.get('/api/history', (req, res) => {
  const limit = Math.min(parseInt(req.query.limit) || 500, 50000);
  const params = [];
  let where = 'WHERE 1=1';

  if (req.query.node) { where += ' AND node_id = ?'; params.push(parseInt(req.query.node)); }
  if (req.query.from) { where += ' AND timestamp >= ?'; params.push(parseInt(req.query.from)); }
  if (req.query.to)   { where += ' AND timestamp <= ?'; params.push(parseInt(req.query.to)); }

  params.push(limit);
  const rows = db.prepare(`SELECT * FROM measurements ${where} ORDER BY timestamp DESC LIMIT ?`).all(...params);
  res.json({ count: rows.length, data: rows });
});

// GET /api/stats
app.get('/api/stats', (req, res) => {
  const stats = db.prepare(`
    SELECT
      COUNT(*)           AS total,
      ROUND(AVG(pm25),1) AS avg_pm25,
      ROUND(MAX(pm25),1) AS max_pm25,
      ROUND(MIN(pm25),1) AS min_pm25,
      ROUND(AVG(pm10),1) AS avg_pm10,
      ROUND(MAX(pm10),1) AS max_pm10,
      COUNT(DISTINCT node_id)  AS node_count,
      MIN(timestamp)     AS first_ts,
      MAX(timestamp)     AS last_ts
    FROM measurements
  `).get();
  res.json(stats);
});

// GET /api/nodes  ← liste les nœuds connus
app.get('/api/nodes', (req, res) => {
  const nodes = db.prepare(`
    SELECT node_id, COUNT(*) AS count, MAX(timestamp) AS last_seen,
           ROUND(AVG(pm25),1) AS avg_pm25, ROUND(AVG(pm10),1) AS avg_pm10
    FROM measurements GROUP BY node_id ORDER BY last_seen DESC
  `).all();
  res.json(nodes);
});

// ─── Dashboard ────────────────────────────────────────────────────────────────
app.get('/', (req, res) => {
  res.setHeader('Content-Type', 'text/html; charset=utf-8');
  res.send(DASHBOARD_HTML);
});

// ─── Start ────────────────────────────────────────────────────────────────────
app.listen(PORT, () => {
  console.log(`[Sensor Sensei API] http://localhost:${PORT}`);
  console.log(`[DB] ${DB_PATH}`);
});

// ─── Dashboard HTML (embarqué) ────────────────────────────────────────────────
const DASHBOARD_HTML = `<!DOCTYPE html>
<html lang="fr">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Sensor Sensei — Dashboard</title>
<script src="https://cdn.jsdelivr.net/npm/chart.js@4.4.2/dist/chart.umd.min.js"></script>
<style>
  :root{--bg:#0d1117;--card:#161b22;--border:#30363d;--accent:#58a6ff;--green:#3fb950;--yellow:#d29922;--red:#f85149;--text:#e6edf3;--muted:#8b949e}
  *{box-sizing:border-box;margin:0;padding:0}
  body{background:var(--bg);color:var(--text);font-family:'Courier New',monospace;padding:20px;max-width:1400px;margin:0 auto}
  h1{color:var(--accent);font-size:1.5em;margin-bottom:4px}
  .subtitle{color:var(--muted);font-size:.85em;margin-bottom:20px}
  .grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));gap:12px;margin-bottom:20px}
  .card{background:var(--card);border:1px solid var(--border);border-radius:8px;padding:16px}
  .card h3{color:var(--muted);font-size:.7em;text-transform:uppercase;letter-spacing:.08em;margin-bottom:8px}
  .big{font-size:2em;font-weight:bold}
  .chart-card{background:var(--card);border:1px solid var(--border);border-radius:8px;padding:16px;margin-bottom:20px}
  .chart-card h3{color:var(--muted);font-size:.75em;text-transform:uppercase;letter-spacing:.08em;margin-bottom:12px}
  .controls{display:flex;gap:10px;flex-wrap:wrap;margin-bottom:16px;align-items:center}
  .controls select,.controls input{background:#21262d;border:1px solid var(--border);color:var(--text);padding:5px 10px;border-radius:6px;font-family:inherit;font-size:.85em}
  .controls button{background:var(--accent);color:#000;border:none;padding:5px 14px;border-radius:6px;cursor:pointer;font-family:inherit;font-size:.85em;font-weight:bold}
  .controls button:hover{opacity:.85}
  table{width:100%;border-collapse:collapse;font-size:.82em}
  th{color:var(--muted);text-align:left;padding:6px 8px;border-bottom:1px solid var(--border);position:sticky;top:0;background:var(--card)}
  td{padding:5px 8px;border-bottom:1px solid #21262d}
  tr:hover td{background:rgba(255,255,255,.02)}
  .tag{display:inline-block;padding:1px 7px;border-radius:10px;font-size:.78em}
  .ok{background:#1a3a2a;color:var(--green);border:1px solid var(--green)}
  .fail{background:#3a1a1a;color:var(--red);border:1px solid var(--red)}
  .table-wrap{max-height:320px;overflow-y:auto;border-radius:6px;border:1px solid var(--border)}
  #status{color:var(--muted);font-size:.75em;margin-top:14px}
  .legend{display:flex;gap:16px;font-size:.75em;margin-top:6px;flex-wrap:wrap}
  .ldot{width:10px;height:10px;border-radius:50%;display:inline-block;margin-right:4px;vertical-align:middle}
</style>
</head>
<body>
<h1>📡 Sensor Sensei — Historique complet</h1>
<p class="subtitle">Données persistantes depuis le serveur maison</p>

<div class="grid">
  <div class="card"><h3>Mesures totales</h3><div class="big" id="s-total">--</div></div>
  <div class="card"><h3>PM2.5 moyen</h3><div class="big" style="color:var(--green)" id="s-avg25">--</div><div style="color:var(--muted);font-size:.8em;margin-top:4px">µg/m³</div></div>
  <div class="card"><h3>PM2.5 max</h3><div class="big" style="color:var(--yellow)" id="s-max25">--</div><div style="color:var(--muted);font-size:.8em;margin-top:4px">µg/m³</div></div>
  <div class="card"><h3>PM10 moyen</h3><div class="big" style="color:var(--accent)" id="s-avg10">--</div><div style="color:var(--muted);font-size:.8em;margin-top:4px">µg/m³</div></div>
  <div class="card"><h3>PM10 max</h3><div class="big" style="color:var(--yellow)" id="s-max10">--</div><div style="color:var(--muted);font-size:.8em;margin-top:4px">µg/m³</div></div>
  <div class="card"><h3>Nœuds actifs</h3><div class="big" style="color:var(--accent)" id="s-nodes">--</div></div>
</div>

<div class="chart-card">
  <h3>Particules fines — tout l'historique</h3>
  <div class="controls">
    <label>Nœud : <select id="filter-node"><option value="">Tous</option></select></label>
    <label>Derniers :
      <select id="filter-limit">
        <option value="100">100</option>
        <option value="200">200</option>
        <option value="500" selected>500</option>
        <option value="1000">1000</option>
        <option value="5000">5000</option>
        <option value="50000">Tout</option>
      </select>
    </label>
    <label>Du : <input type="datetime-local" id="filter-from"></label>
    <label>Au : <input type="datetime-local" id="filter-to"></label>
    <button onclick="loadData()">Actualiser</button>
  </div>
  <div class="legend">
    <span><span class="ldot" style="background:#3fb950"></span>PM2.5 µg/m³</span>
    <span><span class="ldot" style="background:#58a6ff"></span>PM10 µg/m³</span>
    <span><span class="ldot" style="background:rgba(210,153,34,.6)"></span>Seuil OMS PM2.5 (15)</span>
  </div>
  <canvas id="chart" style="margin-top:12px;max-height:320px"></canvas>
</div>

<div class="chart-card">
  <h3>Historique des mesures</h3>
  <div class="table-wrap">
  <table>
    <thead><tr>
      <th>Heure</th><th>Nœud</th><th>PM2.5</th><th>PM10</th><th>Batt</th><th>RSSI</th><th>API</th><th>Gateway</th>
    </tr></thead>
    <tbody id="tbody"></tbody>
  </table>
  </div>
</div>

<div id="status">Chargement...</div>

<script>
const GREEN='#3fb950',BLUE='#58a6ff',YELLOW='#d29922',RED='#f85149';
function qc(v,t){
  if(t==='pm25'){if(v<12)return GREEN;if(v<35)return YELLOW;return RED;}
  if(v<54)return GREEN;if(v<154)return YELLOW;return RED;
}
function fmt(ts){
  if(!ts)return'--';
  return new Date(ts*1000).toLocaleString('fr-FR',{month:'2-digit',day:'2-digit',hour:'2-digit',minute:'2-digit'});
}
function nodeHex(id){return'0x'+id.toString(16).padStart(2,'0').toUpperCase();}

// Chart
const ctx=document.getElementById('chart').getContext('2d');
const chart=new Chart(ctx,{
  type:'line',
  data:{labels:[],datasets:[
    {label:'PM2.5',data:[],borderColor:GREEN,backgroundColor:'rgba(63,185,80,.08)',fill:true,pointRadius:2,tension:.3,borderWidth:2},
    {label:'PM10', data:[],borderColor:BLUE, backgroundColor:'rgba(88,166,255,.06)',fill:true,pointRadius:2,tension:.3,borderWidth:2},
    {label:'Seuil OMS (15)',data:[],borderColor:'rgba(210,153,34,.6)',borderDash:[6,4],pointRadius:0,borderWidth:1,fill:false}
  ]},
  options:{
    animation:false,
    responsive:true,
    interaction:{mode:'index',intersect:false},
    scales:{
      x:{ticks:{color:'#8b949e',maxTicksLimit:12,maxRotation:0},grid:{color:'#21262d'}},
      y:{ticks:{color:'#8b949e'},grid:{color:'#21262d'},title:{display:true,text:'µg/m³',color:'#8b949e'}}
    },
    plugins:{legend:{labels:{color:'#e6edf3',font:{family:'Courier New'}}}}
  }
});

async function loadStats(){
  const r=await fetch('/api/stats');
  const s=await r.json();
  document.getElementById('s-total').textContent=s.total??'--';
  document.getElementById('s-avg25').textContent=s.avg_pm25??'--';
  document.getElementById('s-max25').textContent=s.max_pm25??'--';
  document.getElementById('s-avg10').textContent=s.avg_pm10??'--';
  document.getElementById('s-max10').textContent=s.max_pm10??'--';
  document.getElementById('s-nodes').textContent=s.node_count??'--';
}

async function loadNodes(){
  const r=await fetch('/api/nodes');
  const nodes=await r.json();
  const sel=document.getElementById('filter-node');
  const cur=sel.value;
  sel.innerHTML='<option value="">Tous</option>';
  nodes.forEach(n=>{
    const o=document.createElement('option');
    o.value=n.node_id;
    o.textContent=nodeHex(n.node_id)+' ('+n.count+' mesures)';
    sel.appendChild(o);
  });
  if(cur)sel.value=cur;
}

async function loadData(){
  const limit=document.getElementById('filter-limit').value;
  const node=document.getElementById('filter-node').value;
  const fromVal=document.getElementById('filter-from').value;
  const toVal=document.getElementById('filter-to').value;
  let url='/api/history?limit='+limit;
  if(node)url+='&node='+node;
  if(fromVal)url+='&from='+Math.floor(new Date(fromVal).getTime()/1000);
  if(toVal)url+='&to='+Math.floor(new Date(toVal).getTime()/1000);

  document.getElementById('status').textContent='Chargement...';
  const r=await fetch(url);
  const res=await r.json();
  const data=[...res.data].reverse(); // chronologique

  // Chart
  chart.data.labels=data.map(m=>fmt(m.timestamp));
  chart.data.datasets[0].data=data.map(m=>m.pm25);
  chart.data.datasets[1].data=data.map(m=>m.pm10);
  chart.data.datasets[2].data=data.map(()=>15);
  chart.update();

  // Table
  const rows=res.data.map(m=>\`
    <tr>
      <td>\${fmt(m.timestamp)}</td>
      <td>\${nodeHex(m.node_id)}</td>
      <td style="color:\${qc(m.pm25,'pm25')}">\${m.pm25.toFixed(1)}</td>
      <td style="color:\${qc(m.pm10,'pm10')}">\${m.pm10.toFixed(1)}</td>
      <td>\${m.battery_pct}%</td>
      <td>\${m.rssi} dBm</td>
      <td><span class="tag \${m.sent_to_api?'ok':'fail'}">\${m.sent_to_api?'✓ OK':'✗ FAIL'}</span></td>
      <td style="color:var(--muted);font-size:.85em">\${m.gateway_id||'--'}</td>
    </tr>
  \`).join('');
  document.getElementById('tbody').innerHTML=rows||'<tr><td colspan="8" style="text-align:center;color:var(--muted);padding:20px">Aucune donnée</td></tr>';
  document.getElementById('status').textContent=
    'Affichage de '+res.count+' mesures · Dernière mise à jour : '+new Date().toLocaleTimeString('fr-FR');
}

async function init(){
  await Promise.all([loadStats(), loadNodes()]);
  await loadData();
}

init();
setInterval(()=>{ loadStats(); loadData(); }, 30000);
</script>
</body>
</html>`;
