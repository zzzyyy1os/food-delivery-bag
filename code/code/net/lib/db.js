const fs = require('fs');
const path = require('path');
const Database = require('better-sqlite3');

const DB_PATH = process.env.DB_PATH || path.join(__dirname, '..', 'data', 'iot.db');
fs.mkdirSync(path.dirname(DB_PATH), { recursive: true });

const db = new Database(DB_PATH);
db.pragma('journal_mode = WAL');
db.pragma('busy_timeout = 5000');
db.pragma('synchronous = NORMAL');

db.exec(`
CREATE TABLE IF NOT EXISTS admins (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  username TEXT UNIQUE NOT NULL,
  password_hash TEXT NOT NULL,
  created_at INTEGER NOT NULL,
  last_login_at INTEGER
);

CREATE TABLE IF NOT EXISTS riders (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT NOT NULL,
  phone TEXT,
  invite_code_hash TEXT NOT NULL,
  invite_prefix TEXT NOT NULL,
  device_id INTEGER,
  created_at INTEGER NOT NULL,
  last_login_at INTEGER
);

CREATE TABLE IF NOT EXISTS devices (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT UNIQUE NOT NULL,
  api_key_hash TEXT NOT NULL,
  key_prefix TEXT NOT NULL,
  rider_id INTEGER,
  last_seen_at INTEGER,
  status TEXT NOT NULL DEFAULT 'offline',
  created_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS orders (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  order_no TEXT NOT NULL,
  rider_id INTEGER NOT NULL,
  device_id INTEGER NOT NULL,
  dest_lat REAL NOT NULL,
  dest_lng REAL NOT NULL,
  dest_address TEXT,
  note TEXT,
  status TEXT NOT NULL DEFAULT 'assigned',
  created_at INTEGER NOT NULL,
  assigned_at INTEGER,
  delivered_at INTEGER,
  delivered_distance_m REAL
);
CREATE INDEX IF NOT EXISTS idx_orders_device_status ON orders(device_id, status, created_at);

CREATE TABLE IF NOT EXISTS telemetry (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  device_id INTEGER NOT NULL,
  ts INTEGER NOT NULL,
  lat REAL,
  lng REAL,
  safe INTEGER,
  extra TEXT
);
CREATE INDEX IF NOT EXISTS idx_telemetry_device_ts ON telemetry(device_id, ts);

CREATE TABLE IF NOT EXISTS devices_latest (
  device_id INTEGER PRIMARY KEY,
  lat REAL,
  lng REAL,
  safe INTEGER,
  props TEXT,
  updated_at INTEGER
);

CREATE TABLE IF NOT EXISTS commands (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  device_id INTEGER NOT NULL,
  order_id INTEGER,
  cmd TEXT NOT NULL,
  params TEXT,
  status TEXT NOT NULL DEFAULT 'queued',
  created_at INTEGER NOT NULL,
  sent_at INTEGER,
  ack_at INTEGER,
  result TEXT,
  expires_at INTEGER
);
CREATE INDEX IF NOT EXISTS idx_commands_device_status ON commands(device_id, status, created_at);

CREATE TABLE IF NOT EXISTS events (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  device_id INTEGER,
  order_id INTEGER,
  type TEXT NOT NULL,
  data TEXT,
  created_at INTEGER NOT NULL,
  acknowledged_by TEXT,
  acknowledged_at INTEGER
);
CREATE INDEX IF NOT EXISTS idx_events_created ON events(created_at);
`);

const riderCols = db.prepare('PRAGMA table_info(riders)').all();
if (!riderCols.some((c) => c.name === 'invite_code')) {
  db.exec('ALTER TABLE riders ADD COLUMN invite_code TEXT');
}
if (!riderCols.some((c) => c.name === 'max_active_orders')) {
  db.exec('ALTER TABLE riders ADD COLUMN max_active_orders INTEGER NOT NULL DEFAULT 3');
}

const orderCols = db.prepare('PRAGMA table_info(orders)').all();
if (!orderCols.some((c) => c.name === 'slot_no')) {
  db.exec('ALTER TABLE orders ADD COLUMN slot_no INTEGER');
}

module.exports = db;
