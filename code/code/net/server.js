const path = require('path');
const express = require('express');
const db = require('./lib/db');
const {
  hashPassword,
  verifyPassword,
  sha256,
  randomToken,
  signSession,
  readSession,
  parseCookies,
  generateInviteCode,
  safeEqualHex,
  rateLimit,
} = require('./lib/auth');
const { haversine } = require('./lib/geo');
const sse = require('./lib/sse');

const PORT = Number(process.env.PORT || 3000);
const AMAP_KEY = process.env.AMAP_KEY || '';
const AMAP_SECURITY = process.env.AMAP_SECURITY || '';
const RETENTION_DAYS = Number(process.env.RETENTION_DAYS || 7);
const DELIVERY_RADIUS_M = Number(process.env.DELIVERY_RADIUS_M || 50);
const ARRIVING_RADIUS_M = Number(process.env.ARRIVING_RADIUS_M || 200);
const OFFLINE_AFTER_MS = Number(process.env.OFFLINE_AFTER_MS || 15000);
const SESSION_TTL_MS = 7 * 24 * 3600 * 1000;
const RIDER_SESSION_TTL_MS = 30 * 24 * 3600 * 1000;

const app = express();
app.set('trust proxy', 'loopback');
app.use(express.json({ limit: '64kb' }));

// ---------------------------------------------------------------- bootstrap
const adminCount = db.prepare('SELECT COUNT(*) AS c FROM admins').get().c;
if (adminCount === 0) {
  const username = process.env.ADMIN_USERNAME || 'admin';
  const password = process.env.ADMIN_INITIAL_PASSWORD || 'nimda';
  db.prepare('INSERT INTO admins (username, password_hash, created_at) VALUES (?, ?, ?)').run(
    username,
    hashPassword(password),
    Date.now()
  );
  console.log(`[bootstrap] created admin account "${username}"`);
}

// ---------------------------------------------------------------- helpers
function setCookie(res, name, value, maxAgeSec) {
  res.append(
    'Set-Cookie',
    `${name}=${encodeURIComponent(value)}; Path=/; HttpOnly; SameSite=Lax; Max-Age=${maxAgeSec}`
  );
}

function clearCookie(res, name) {
  res.append('Set-Cookie', `${name}=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0`);
}

function getSession(req, name) {
  const cookies = parseCookies(req.headers.cookie || '');
  return readSession(cookies[name]);
}

function requireAdmin(req, res, next) {
  const session = getSession(req, 'admin_session');
  if (!session || session.kind !== 'admin') {
    return res.status(401).json({ code: 401, msg: '未登录' });
  }
  const admin = db.prepare('SELECT id, username FROM admins WHERE id = ?').get(session.uid);
  if (!admin) return res.status(401).json({ code: 401, msg: '未登录' });
  req.admin = admin;
  return next();
}

function requireRider(req, res, next) {
  const session = getSession(req, 'rider_session');
  if (!session || session.kind !== 'rider') {
    return res.status(401).json({ code: 401, msg: '未登录' });
  }
  const rider = db.prepare('SELECT * FROM riders WHERE id = ?').get(session.uid);
  if (!rider) return res.status(401).json({ code: 401, msg: '未登录' });
  req.rider = rider;
  return next();
}

function deviceAuth(req, res, next) {
  const key = req.get('x-device-key') || '';
  if (!key) return res.status(401).json({ ok: false, error: 'missing X-Device-Key' });
  const hash = sha256(key);
  const devices = db.prepare('SELECT * FROM devices').all();
  const device = devices.find((d) => safeEqualHex(d.api_key_hash, hash));
  if (!device) return res.status(401).json({ ok: false, error: 'invalid device key' });
  req.device = device;
  return next();
}

function enqueueCommand(deviceId, cmd, params, { ttlMs = 300000, orderId = null } = {}) {
  const now = Date.now();
  const info = db
    .prepare(
      `INSERT INTO commands (device_id, order_id, cmd, params, status, created_at, expires_at)
       VALUES (?, ?, ?, ?, 'queued', ?, ?)`
    )
    .run(deviceId, orderId, cmd, JSON.stringify(params || {}), now, ttlMs ? now + ttlMs : null);
  sse.broadcast('admin', 'command', { id: Number(info.lastInsertRowid), deviceId, cmd, orderId });
  return Number(info.lastInsertRowid);
}

function takePendingCommands(deviceId) {
  const now = Date.now();
  const rows = db
    .prepare(
      `SELECT * FROM commands
       WHERE device_id = ? AND status = 'queued' AND (expires_at IS NULL OR expires_at > ?)
       ORDER BY created_at ASC LIMIT 20`
    )
    .all(deviceId, now);
  if (rows.length) {
    const mark = db.prepare(`UPDATE commands SET status = 'sent', sent_at = ? WHERE id = ?`);
    const tx = db.transaction((list) => {
      for (const row of list) mark.run(now, row.id);
    });
    tx(rows);
  }
  return rows.map((row) => ({
    id: row.id,
    cmd: row.cmd,
    params: row.params ? JSON.parse(row.params) : {},
  }));
}

function notifyRider(riderId, event, data) {
  if (riderId) sse.broadcast(`rider:${riderId}`, event, data);
}

function num(value, fallback = null) {
  const n = Number(value);
  return Number.isFinite(n) ? n : fallback;
}

function parseMaxActiveOrders(value) {
  if (value === undefined || value === null || value === '') return 3;
  const n = Number(value);
  if (!Number.isFinite(n)) return 3;
  return Math.max(0, Math.min(Math.round(n), 100));
}

// ---------------------------------------------------------------- health/config
app.get('/health', (req, res) => {
  res.json({ ok: true, time: Date.now(), sseClients: sse.count() });
});

app.get('/api/amap-config', (req, res) => {
  const admin = getSession(req, 'admin_session');
  const rider = getSession(req, 'rider_session');
  if (!admin && !rider) return res.status(401).json({ code: 401, msg: '未登录' });
  return res.json({ code: 0, data: { key: AMAP_KEY, securityCode: AMAP_SECURITY } });
});

// ---------------------------------------------------------------- admin auth
app.post('/api/admin/login', (req, res) => {
  const username = String(req.body?.username || '').trim();
  const password = String(req.body?.password || '');
  if (!rateLimit(`admin:${req.ip}:${username}`, 5, 15 * 60 * 1000)) {
    return res.status(429).json({ code: 429, msg: '尝试次数过多，请 15 分钟后再试' });
  }
  const admin = db.prepare('SELECT * FROM admins WHERE username = ?').get(username);
  if (!admin || !verifyPassword(password, admin.password_hash)) {
    return res.status(401).json({ code: 401, msg: '用户名或密码错误' });
  }
  db.prepare('UPDATE admins SET last_login_at = ? WHERE id = ?').run(Date.now(), admin.id);
  const token = signSession({ kind: 'admin', uid: admin.id, exp: Date.now() + SESSION_TTL_MS });
  setCookie(res, 'admin_session', token, Math.floor(SESSION_TTL_MS / 1000));
  return res.json({ code: 0, data: { username: admin.username } });
});

app.post('/api/admin/logout', (req, res) => {
  clearCookie(res, 'admin_session');
  res.json({ code: 0 });
});

app.get('/api/admin/me', requireAdmin, (req, res) => {
  res.json({ code: 0, data: { username: req.admin.username } });
});

app.post('/api/admin/password', requireAdmin, (req, res) => {
  const oldPassword = String(req.body?.oldPassword || '');
  const newPassword = String(req.body?.newPassword || '');
  if (newPassword.length < 6) {
    return res.status(400).json({ code: 400, msg: '新密码至少 6 位' });
  }
  const admin = db.prepare('SELECT * FROM admins WHERE id = ?').get(req.admin.id);
  if (!verifyPassword(oldPassword, admin.password_hash)) {
    return res.status(400).json({ code: 400, msg: '原密码不正确' });
  }
  db.prepare('UPDATE admins SET password_hash = ? WHERE id = ?').run(
    hashPassword(newPassword),
    admin.id
  );
  res.json({ code: 0, msg: '密码已更新' });
});

// ---------------------------------------------------------------- admin stats
app.get('/api/admin/stats', requireAdmin, (req, res) => {
  const dayAgo = Date.now() - 24 * 3600 * 1000;
  res.json({
    code: 0,
    data: {
      devicesTotal: db.prepare('SELECT COUNT(*) AS c FROM devices').get().c,
      devicesOnline: db.prepare(`SELECT COUNT(*) AS c FROM devices WHERE status = 'online'`).get().c,
      ridersTotal: db.prepare('SELECT COUNT(*) AS c FROM riders').get().c,
      activeOrders: db
        .prepare(`SELECT COUNT(*) AS c FROM orders WHERE status IN ('assigned','arriving')`)
        .get().c,
      unackedEvents: db.prepare('SELECT COUNT(*) AS c FROM events WHERE acknowledged_at IS NULL').get()
        .c,
      deliveredToday: db
        .prepare(`SELECT COUNT(*) AS c FROM orders WHERE status = 'delivered' AND delivered_at >= ?`)
        .get(dayAgo).c,
      deliveredTotal: db.prepare(`SELECT COUNT(*) AS c FROM orders WHERE status = 'delivered'`).get()
        .c,
    },
  });
});

// ---------------------------------------------------------------- admin devices
app.get('/api/admin/devices', requireAdmin, (req, res) => {
  const rows = db
    .prepare(
      `SELECT d.id, d.name, d.key_prefix, d.status, d.last_seen_at, d.created_at,
              r.id AS rider_id, r.name AS rider_name,
              l.lat, l.lng, l.safe, l.updated_at
       FROM devices d
       LEFT JOIN riders r ON r.id = d.rider_id
       LEFT JOIN devices_latest l ON l.device_id = d.id
       ORDER BY d.id ASC`
    )
    .all();
  res.json({ code: 0, data: rows });
});

app.post('/api/admin/devices', requireAdmin, (req, res) => {
  const name = String(req.body?.name || '').trim();
  if (!name || name.length > 40) {
    return res.status(400).json({ code: 400, msg: '设备名称必填，且不超过 40 字' });
  }
  if (db.prepare('SELECT id FROM devices WHERE name = ?').get(name)) {
    return res.status(409).json({ code: 409, msg: '设备名称已存在' });
  }
  const apiKey = `dv_${randomToken(24)}`;
  const info = db
    .prepare(
      `INSERT INTO devices (name, api_key_hash, key_prefix, status, created_at)
       VALUES (?, ?, ?, 'offline', ?)`
    )
    .run(name, sha256(apiKey), apiKey.slice(0, 10), Date.now());
  res.json({ code: 0, data: { id: Number(info.lastInsertRowid), name, apiKey } });
});

app.post('/api/admin/devices/:id/update', requireAdmin, (req, res) => {
  const id = Number(req.params.id);
  const device = db.prepare('SELECT id FROM devices WHERE id = ?').get(id);
  if (!device) return res.status(404).json({ code: 404, msg: '设备不存在' });
  const name = String(req.body?.name || '').trim();
  if (!name || name.length > 40) {
    return res.status(400).json({ code: 400, msg: '设备名称必填，且不超过 40 字' });
  }
  const dup = db.prepare('SELECT id FROM devices WHERE name = ? AND id != ?').get(name, id);
  if (dup) return res.status(409).json({ code: 409, msg: '设备名称已存在' });
  db.prepare('UPDATE devices SET name = ? WHERE id = ?').run(name, id);
  res.json({ code: 0 });
});

app.post('/api/admin/devices/:id/rotate-key', requireAdmin, (req, res) => {
  const device = db.prepare('SELECT * FROM devices WHERE id = ?').get(Number(req.params.id));
  if (!device) return res.status(404).json({ code: 404, msg: '设备不存在' });
  const apiKey = `dv_${randomToken(24)}`;
  db.prepare('UPDATE devices SET api_key_hash = ?, key_prefix = ? WHERE id = ?').run(
    sha256(apiKey),
    apiKey.slice(0, 10),
    device.id
  );
  res.json({ code: 0, data: { apiKey } });
});

app.delete('/api/admin/devices/:id', requireAdmin, (req, res) => {
  const id = Number(req.params.id);
  const device = db.prepare('SELECT id FROM devices WHERE id = ?').get(id);
  if (!device) return res.status(404).json({ code: 404, msg: '设备不存在' });
  const tx = db.transaction(() => {
    db.prepare('UPDATE riders SET device_id = NULL WHERE device_id = ?').run(id);
    db.prepare('DELETE FROM devices_latest WHERE device_id = ?').run(id);
    db.prepare('DELETE FROM devices WHERE id = ?').run(id);
  });
  tx();
  res.json({ code: 0 });
});

app.get('/api/admin/devices/:id/latest', requireAdmin, (req, res) => {
  const id = Number(req.params.id);
  const device = db.prepare('SELECT * FROM devices WHERE id = ?').get(id);
  if (!device) return res.status(404).json({ code: 404, msg: '设备不存在' });
  const latest = db.prepare('SELECT * FROM devices_latest WHERE device_id = ?').get(id) || null;
  const activeOrder =
    db
      .prepare(
        `SELECT id, order_no, dest_lat, dest_lng, dest_address, status, slot_no, created_at
         FROM orders WHERE device_id = ? AND status IN ('assigned','arriving')
         ORDER BY created_at ASC LIMIT 1`
      )
      .get(id) || null;
  res.json({
    code: 0,
    data: {
      device: { id: device.id, name: device.name, status: device.status, last_seen_at: device.last_seen_at },
      latest,
      activeOrder,
    },
  });
});

app.get('/api/admin/devices/:id/history', requireAdmin, (req, res) => {
  const id = Number(req.params.id);
  if (!db.prepare('SELECT id FROM devices WHERE id = ?').get(id)) {
    return res.status(404).json({ code: 404, msg: '设备不存在' });
  }
  const now = Date.now();
  const to = num(req.query.to, now) || now;
  const from = num(req.query.from, to - 3600 * 1000) || to - 3600 * 1000;
  const interval = Math.max(1000, Math.min(num(req.query.interval, 60000) || 60000, 3600 * 1000));
  const maxPoints = Math.max(10, Math.min(num(req.query.maxPoints, 1000) || 1000, 2000));
  const rows = db
    .prepare(
      `SELECT (ts / ?) * ? AS bucket, AVG(lat) AS lat, AVG(lng) AS lng,
              AVG(safe) AS safe, COUNT(*) AS samples, MAX(ts) AS ts
       FROM telemetry
       WHERE device_id = ? AND ts >= ? AND ts <= ?
       GROUP BY bucket ORDER BY bucket ASC`
    )
    .all(interval, interval, id, from, to);
  const step = Math.max(1, Math.ceil(rows.length / maxPoints));
  const points = rows.filter((_, i) => i % step === 0 || i === rows.length - 1);
  res.json({ code: 0, data: { from, to, interval, points } });
});

// ---------------------------------------------------------------- admin riders
app.get('/api/admin/riders', requireAdmin, (req, res) => {
  const rows = db
    .prepare(
      `SELECT r.id, r.name, r.phone, r.invite_prefix, r.invite_code, r.max_active_orders,
              r.device_id, r.created_at, r.last_login_at,
              d.name AS device_name, d.status AS device_status
       FROM riders r LEFT JOIN devices d ON d.id = r.device_id
       ORDER BY r.id ASC`
    )
    .all();
  res.json({ code: 0, data: rows });
});

app.post('/api/admin/riders', requireAdmin, (req, res) => {
  const name = String(req.body?.name || '').trim();
  const phone = String(req.body?.phone || '').trim();
  if (!name || name.length > 40) {
    return res.status(400).json({ code: 400, msg: '骑手姓名必填，且不超过 40 字' });
  }
  const code = generateInviteCode(8);
  const maxActiveOrders = parseMaxActiveOrders(req.body?.maxActiveOrders);
  const info = db
    .prepare(
      `INSERT INTO riders (name, phone, invite_code_hash, invite_prefix, invite_code, max_active_orders, created_at)
       VALUES (?, ?, ?, ?, ?, ?, ?)`
    )
    .run(name, phone || null, sha256(code), code.slice(0, 2), code, maxActiveOrders, Date.now());
  res.json({ code: 0, data: { id: Number(info.lastInsertRowid), name, inviteCode: code } });
});

app.post('/api/admin/riders/:id/update', requireAdmin, (req, res) => {
  const id = Number(req.params.id);
  const rider = db.prepare('SELECT id FROM riders WHERE id = ?').get(id);
  if (!rider) return res.status(404).json({ code: 404, msg: '骑手不存在' });
  const name = String(req.body?.name || '').trim();
  const phone = String(req.body?.phone || '').trim();
  const maxActiveOrders = parseMaxActiveOrders(req.body?.maxActiveOrders);
  if (!name || name.length > 40) {
    return res.status(400).json({ code: 400, msg: '骑手姓名必填，且不超过 40 字' });
  }
  db.prepare(
    'UPDATE riders SET name = ?, phone = ?, max_active_orders = ? WHERE id = ?'
  ).run(name, phone || null, maxActiveOrders, id);
  res.json({ code: 0 });
});

app.post('/api/admin/riders/:id/rotate-invite', requireAdmin, (req, res) => {
  const rider = db.prepare('SELECT * FROM riders WHERE id = ?').get(Number(req.params.id));
  if (!rider) return res.status(404).json({ code: 404, msg: '骑手不存在' });
  const code = generateInviteCode(8);
  db.prepare(
    'UPDATE riders SET invite_code_hash = ?, invite_prefix = ?, invite_code = ? WHERE id = ?'
  ).run(sha256(code), code.slice(0, 2), code, rider.id);
  res.json({ code: 0, data: { inviteCode: code } });
});

app.post('/api/admin/riders/:id/bind-device', requireAdmin, (req, res) => {
  const rider = db.prepare('SELECT * FROM riders WHERE id = ?').get(Number(req.params.id));
  if (!rider) return res.status(404).json({ code: 404, msg: '骑手不存在' });
  const deviceId = req.body?.deviceId === null ? null : Number(req.body?.deviceId);
  if (deviceId === null) {
    const tx = db.transaction(() => {
      db.prepare('UPDATE devices SET rider_id = NULL WHERE rider_id = ?').run(rider.id);
      db.prepare('UPDATE riders SET device_id = NULL WHERE id = ?').run(rider.id);
    });
    tx();
    return res.json({ code: 0 });
  }
  const device = db.prepare('SELECT * FROM devices WHERE id = ?').get(deviceId);
  if (!device) return res.status(404).json({ code: 404, msg: '设备不存在' });
  const tx = db.transaction(() => {
    db.prepare('UPDATE riders SET device_id = NULL WHERE device_id = ?').run(deviceId);
    db.prepare('UPDATE riders SET device_id = ? WHERE id = ?').run(deviceId, rider.id);
    db.prepare('UPDATE devices SET rider_id = ? WHERE id = ?').run(rider.id, deviceId);
    db.prepare('UPDATE devices SET rider_id = NULL WHERE id != ? AND rider_id = ?').run(
      deviceId,
      rider.id
    );
  });
  tx();
  res.json({ code: 0 });
});

app.delete('/api/admin/riders/:id', requireAdmin, (req, res) => {
  const id = Number(req.params.id);
  const rider = db.prepare('SELECT id FROM riders WHERE id = ?').get(id);
  if (!rider) return res.status(404).json({ code: 404, msg: '骑手不存在' });
  const tx = db.transaction(() => {
    db.prepare('UPDATE devices SET rider_id = NULL WHERE rider_id = ?').run(id);
    db.prepare('DELETE FROM riders WHERE id = ?').run(id);
  });
  tx();
  res.json({ code: 0 });
});

// ---------------------------------------------------------------- admin orders
app.get('/api/admin/orders', requireAdmin, (req, res) => {
  const status = String(req.query.status || '').trim();
  const deviceId = num(req.query.deviceId, null);
  const limit = Math.min(num(req.query.limit, 100) || 100, 300);
  let sql = `SELECT o.*, r.name AS rider_name, d.name AS device_name
             FROM orders o
             LEFT JOIN riders r ON r.id = o.rider_id
             LEFT JOIN devices d ON d.id = o.device_id WHERE 1 = 1`;
  const params = [];
  if (status) {
    sql += ' AND o.status = ?';
    params.push(status);
  }
  if (deviceId) {
    sql += ' AND o.device_id = ?';
    params.push(deviceId);
  }
  sql += ' ORDER BY o.created_at DESC LIMIT ?';
  params.push(limit);
  res.json({ code: 0, data: db.prepare(sql).all(...params) });
});

app.post('/api/admin/orders/:id/deliver', requireAdmin, (req, res) => {
  const id = Number(req.params.id);
  const order = db.prepare('SELECT * FROM orders WHERE id = ?').get(id);
  if (!order) return res.status(404).json({ code: 404, msg: '订单不存在' });
  if (order.status === 'delivered') {
    return res.status(400).json({ code: 400, msg: '订单已是送达状态' });
  }
  if (order.status === 'cancelled') {
    return res.status(400).json({ code: 400, msg: '订单已取消' });
  }
  const now = Date.now();
  db.prepare(
    `UPDATE orders SET status = 'delivered', delivered_at = ?, delivered_distance_m = NULL WHERE id = ?`
  ).run(now, id);
  enqueueCommand(
    order.device_id,
    'delivered',
    { order_id: id, order_no: order.order_no, slot: order.slot_no, distance_m: null, manual: true },
    { orderId: id, ttlMs: 5 * 60 * 1000 }
  );
  const payload = { id, order_no: order.order_no, status: 'delivered', manual: true };
  notifyRider(order.rider_id, 'order', payload);
  sse.broadcast('admin', 'order', { ...payload, deviceId: order.device_id });
  res.json({ code: 0 });
});

app.post('/api/admin/orders/bulk-delete', requireAdmin, (req, res) => {
  const ids = Array.isArray(req.body?.ids)
    ? req.body.ids.map(Number).filter((n) => Number.isInteger(n) && n > 0).slice(0, 500)
    : [];
  if (!ids.length) return res.status(400).json({ code: 400, msg: '请选择要删除的订单' });
  const placeholders = ids.map(() => '?').join(',');
  const tx = db.transaction(() => {
    db.prepare(`DELETE FROM commands WHERE order_id IN (${placeholders})`).run(...ids);
    return db.prepare(`DELETE FROM orders WHERE id IN (${placeholders})`).run(...ids);
  });
  const info = tx();
  res.json({ code: 0, data: { deleted: info.changes } });
});

app.post('/api/admin/orders/:id/cancel', requireAdmin, (req, res) => {
  const id = Number(req.params.id);
  const order = db.prepare('SELECT * FROM orders WHERE id = ?').get(id);
  if (!order) return res.status(404).json({ code: 404, msg: '订单不存在' });
  if (order.status === 'delivered') {
    return res.status(400).json({ code: 400, msg: '订单已送达，无法取消' });
  }
  db.prepare(`UPDATE orders SET status = 'cancelled' WHERE id = ?`).run(id);
  enqueueCommand(
    order.device_id,
    'order_cancelled',
    { order_no: order.order_no, order_id: id, slot: order.slot_no },
    { orderId: id }
  );
  notifyRider(order.rider_id, 'order', { id, order_no: order.order_no, status: 'cancelled' });
  sse.broadcast('admin', 'order', { id, order_no: order.order_no, status: 'cancelled' });
  res.json({ code: 0 });
});

// ---------------------------------------------------------------- admin events
app.get('/api/admin/events', requireAdmin, (req, res) => {
  const unacked = String(req.query.unacked || '') === '1';
  const limit = Math.min(num(req.query.limit, 100) || 100, 300);
  const sql = `SELECT e.*, d.name AS device_name FROM events e
               LEFT JOIN devices d ON d.id = e.device_id
               ${unacked ? 'WHERE e.acknowledged_at IS NULL' : ''}
               ORDER BY e.created_at DESC LIMIT ?`;
  res.json({ code: 0, data: db.prepare(sql).all(limit) });
});

app.post('/api/admin/events/bulk-delete', requireAdmin, (req, res) => {
  const ids = Array.isArray(req.body?.ids)
    ? req.body.ids.map(Number).filter((n) => Number.isInteger(n) && n > 0).slice(0, 500)
    : [];
  if (!ids.length) return res.status(400).json({ code: 400, msg: '请选择要删除的记录' });
  const placeholders = ids.map(() => '?').join(',');
  const info = db.prepare(`DELETE FROM events WHERE id IN (${placeholders})`).run(...ids);
  res.json({ code: 0, data: { deleted: info.changes } });
});

app.post('/api/admin/events/:id/ack', requireAdmin, (req, res) => {
  const id = Number(req.params.id);
  const event = db.prepare('SELECT * FROM events WHERE id = ?').get(id);
  if (!event) return res.status(404).json({ code: 404, msg: '事件不存在' });
  if (!event.acknowledged_at) {
    db.prepare(`UPDATE events SET acknowledged_by = 'admin', acknowledged_at = ? WHERE id = ?`).run(
      Date.now(),
      id
    );
    enqueueCommand(event.device_id, 'alarm_ack', { event_id: id }, { ttlMs: 120000 });
  }
  res.json({ code: 0 });
});

app.get('/api/admin/stream', requireAdmin, (req, res) => {
  sse.addClient(req, res, 'admin');
});

// ---------------------------------------------------------------- rider auth
app.post('/api/rider/login', (req, res) => {
  const code = String(req.body?.inviteCode || '').trim().toUpperCase();
  if (!rateLimit(`rider:${req.ip}`, 5, 15 * 60 * 1000)) {
    return res.status(429).json({ code: 429, msg: '尝试次数过多，请 15 分钟后再试' });
  }
  if (!code) return res.status(400).json({ code: 400, msg: '请输入邀请码' });
  const hash = sha256(code);
  const riders = db.prepare('SELECT * FROM riders').all();
  const rider = riders.find((r) => safeEqualHex(r.invite_code_hash, hash));
  if (!rider) return res.status(401).json({ code: 401, msg: '邀请码不正确' });
  db.prepare('UPDATE riders SET last_login_at = ? WHERE id = ?').run(Date.now(), rider.id);
  const token = signSession({ kind: 'rider', uid: rider.id, exp: Date.now() + RIDER_SESSION_TTL_MS });
  setCookie(res, 'rider_session', token, Math.floor(RIDER_SESSION_TTL_MS / 1000));
  return res.json({ code: 0, data: { id: rider.id, name: rider.name } });
});

app.post('/api/rider/logout', (req, res) => {
  clearCookie(res, 'rider_session');
  res.json({ code: 0 });
});

app.get('/api/rider/me', requireRider, (req, res) => {
  const activeCount = db
    .prepare(`SELECT COUNT(*) AS c FROM orders WHERE rider_id = ? AND status IN ('assigned','arriving')`)
    .get(req.rider.id).c;
  res.json({
    code: 0,
    data: {
      id: req.rider.id,
      name: req.rider.name,
      deviceId: req.rider.device_id,
      maxActiveOrders: req.rider.max_active_orders,
      activeCount,
    },
  });
});

// ---------------------------------------------------------------- rider data
app.get('/api/rider/device', requireRider, (req, res) => {
  const rider = req.rider;
  if (!rider.device_id) return res.json({ code: 0, data: { device: null, activeOrder: null } });
  const device =
    db
      .prepare(
        `SELECT d.id, d.name, d.status, d.last_seen_at, l.lat, l.lng, l.safe, l.updated_at
         FROM devices d LEFT JOIN devices_latest l ON l.device_id = d.id WHERE d.id = ?`
      )
      .get(rider.device_id) || null;
  const activeOrder =
    db
      .prepare(
        `SELECT id, order_no, dest_lat, dest_lng, dest_address, status, slot_no, created_at
         FROM orders WHERE device_id = ? AND status IN ('assigned','arriving')
         ORDER BY created_at ASC LIMIT 1`
      )
      .get(rider.device_id) || null;
  res.json({ code: 0, data: { device, activeOrder } });
});

app.get('/api/rider/orders', requireRider, (req, res) => {
  const rows = db
    .prepare(
      `SELECT id, order_no, dest_lat, dest_lng, dest_address, note, status, slot_no, created_at,
              delivered_at, delivered_distance_m
       FROM orders WHERE rider_id = ? ORDER BY created_at DESC LIMIT 100`
    )
    .all(req.rider.id);
  res.json({ code: 0, data: rows });
});

app.post('/api/rider/orders', requireRider, (req, res) => {
  const rider = req.rider;
  if (!rider.device_id) {
    return res.status(400).json({ code: 400, msg: '尚未绑定外卖箱，请联系管理员' });
  }
  const device = db.prepare('SELECT * FROM devices WHERE id = ?').get(rider.device_id);
  if (!device) return res.status(400).json({ code: 400, msg: '绑定的外卖箱不存在' });

  const activeCount = db
    .prepare(`SELECT COUNT(*) AS c FROM orders WHERE rider_id = ? AND status IN ('assigned','arriving')`)
    .get(rider.id).c;
  if (rider.max_active_orders > 0 && activeCount >= rider.max_active_orders) {
    return res.status(409).json({
      code: 409,
      msg: `进行中订单已达上限（${rider.max_active_orders} 单），请先完成配送`,
    });
  }

  const dest = req.body?.dest || req.body?.destination || {};
  const lat = num(dest.lat ?? dest.latitude);
  const lng = num(dest.lng ?? dest.longitude);
  if (lat === null || lng === null || lat < -90 || lat > 90 || lng < -180 || lng > 180) {
    return res.status(400).json({ code: 400, msg: '目的地经纬度无效' });
  }
  const orderNoRaw = String(req.body?.order_no || '').trim();
  if (orderNoRaw.length > 64) {
    return res.status(400).json({ code: 400, msg: '订单号不超过 64 字' });
  }
  const orderNo = orderNoRaw || `ORD-${Date.now().toString(36).toUpperCase()}`;
  const address = String(req.body?.address || dest.address || '').trim().slice(0, 200);
  const note = String(req.body?.note || '').trim().slice(0, 200);
  const now = Date.now();
  const info = db
    .prepare(
      `INSERT INTO orders (order_no, rider_id, device_id, dest_lat, dest_lng, dest_address, note, status, created_at, assigned_at)
       VALUES (?, ?, ?, ?, ?, ?, ?, 'assigned', ?, ?)`
    )
    .run(orderNo, rider.id, device.id, lat, lng, address || null, note || null, now, now);
  const orderId = Number(info.lastInsertRowid);

  enqueueCommand(
    device.id,
    'new_order',
    { order_id: orderId, order_no: orderNo, destination: { lat, lng }, address },
    { orderId, ttlMs: 5 * 60 * 1000 }
  );

  const payload = { id: orderId, order_no: orderNo, status: 'assigned', dest_lat: lat, dest_lng: lng, dest_address: address };
  notifyRider(rider.id, 'order', payload);
  sse.broadcast('admin', 'order', { ...payload, deviceId: device.id, riderId: rider.id });
  res.json({ code: 0, data: { id: orderId, order_no: orderNo } });
});

app.get('/api/rider/events', requireRider, (req, res) => {
  if (!req.rider.device_id) return res.json({ code: 0, data: [] });
  const rows = db
    .prepare(
      `SELECT * FROM events WHERE device_id = ? ORDER BY created_at DESC LIMIT 50`
    )
    .all(req.rider.device_id);
  res.json({ code: 0, data: rows });
});

app.post('/api/rider/events/:id/ack', requireRider, (req, res) => {
  const id = Number(req.params.id);
  const event = db.prepare('SELECT * FROM events WHERE id = ?').get(id);
  if (!event) return res.status(404).json({ code: 404, msg: '事件不存在' });
  if (!req.rider.device_id || event.device_id !== req.rider.device_id) {
    return res.status(403).json({ code: 403, msg: '无权操作' });
  }
  if (!event.acknowledged_at) {
    db.prepare(`UPDATE events SET acknowledged_by = 'rider', acknowledged_at = ? WHERE id = ?`).run(
      Date.now(),
      id
    );
    enqueueCommand(event.device_id, 'alarm_ack', { event_id: id }, { ttlMs: 120000 });
  }
  res.json({ code: 0 });
});

app.get('/api/rider/stream', requireRider, (req, res) => {
  sse.addClient(req, res, `rider:${req.rider.id}`);
});

// ---------------------------------------------------------------- device API
app.post('/api/v1/device/report', deviceAuth, (req, res) => {
  const device = req.device;
  const now = Date.now();
  const body = req.body || {};
  let ts = num(body.ts, now);
  if (ts === null || Math.abs(ts - now) > 5 * 60 * 1000) ts = now;

  const pos = body.position && typeof body.position === 'object' ? body.position : body;
  let lat = num(pos.lat ?? pos.latitude);
  let lng = num(pos.lng ?? pos.longitude);
  if (lat !== null && (lat < -90 || lat > 90)) lat = null;
  if (lng !== null && (lng < -180 || lng > 180)) lng = null;
  const safe = typeof body.safe === 'boolean' ? (body.safe ? 1 : 0) : null;
  const props = body.props && typeof body.props === 'object' ? body.props : null;

  const tx = db.transaction(() => {
    db.prepare(
      `INSERT INTO telemetry (device_id, ts, lat, lng, safe, extra) VALUES (?, ?, ?, ?, ?, ?)`
    ).run(device.id, ts, lat, lng, safe, props ? JSON.stringify(props) : null);
    db.prepare(
      `INSERT INTO devices_latest (device_id, lat, lng, safe, props, updated_at)
       VALUES (?, ?, ?, ?, ?, ?)
       ON CONFLICT(device_id) DO UPDATE SET
         lat = COALESCE(excluded.lat, lat),
         lng = COALESCE(excluded.lng, lng),
         safe = COALESCE(excluded.safe, safe),
         props = COALESCE(excluded.props, props),
         updated_at = excluded.updated_at`
    ).run(device.id, lat, lng, safe, props ? JSON.stringify(props) : null, now);
    db.prepare(`UPDATE devices SET last_seen_at = ?, status = 'online' WHERE id = ?`).run(
      now,
      device.id
    );
  });
  tx();

  let deliveredOrder = null;
  if (lat !== null && lng !== null) {
    const active = db
      .prepare(
        `SELECT * FROM orders WHERE device_id = ? AND status IN ('assigned','arriving')
         ORDER BY created_at ASC LIMIT 1`
      )
      .get(device.id);
    if (active) {
      const distance = haversine(lng, lat, active.dest_lng, active.dest_lat);
      if (distance <= DELIVERY_RADIUS_M) {
        db.prepare(
          `UPDATE orders SET status = 'delivered', delivered_at = ?, delivered_distance_m = ? WHERE id = ?`
        ).run(now, distance, active.id);
        enqueueCommand(
          device.id,
          'delivered',
          { order_id: active.id, order_no: active.order_no, slot: active.slot_no, distance_m: Math.round(distance) },
          { orderId: active.id, ttlMs: 5 * 60 * 1000 }
        );
        deliveredOrder = active;
        const payload = { id: active.id, order_no: active.order_no, status: 'delivered', distance_m: Math.round(distance) };
        notifyRider(active.rider_id, 'order', payload);
        sse.broadcast('admin', 'order', { ...payload, deviceId: device.id });
      } else if (distance <= ARRIVING_RADIUS_M && active.status === 'assigned') {
        db.prepare(`UPDATE orders SET status = 'arriving' WHERE id = ?`).run(active.id);
        const payload = { id: active.id, order_no: active.order_no, status: 'arriving', distance_m: Math.round(distance) };
        notifyRider(active.rider_id, 'order', payload);
        sse.broadcast('admin', 'order', { ...payload, deviceId: device.id });
      }
    }
  }

  const positionPayload = {
    id: device.id,
    name: device.name,
    status: 'online',
    lat,
    lng,
    safe,
    ts: now,
  };
  sse.broadcast('admin', 'device', positionPayload);
  notifyRider(device.rider_id, 'device', positionPayload);

  const commands = takePendingCommands(device.id);
  res.json({ ok: true, serverTime: Date.now(), commands });
});

app.get('/api/v1/device/commands', deviceAuth, (req, res) => {
  const commands = takePendingCommands(req.device.id);
  res.json({ ok: true, serverTime: Date.now(), commands });
});

app.post('/api/v1/device/commands/:id/ack', deviceAuth, (req, res) => {
  const id = Number(req.params.id);
  const command = db.prepare('SELECT * FROM commands WHERE id = ?').get(id);
  if (!command || command.device_id !== req.device.id) {
    return res.status(404).json({ ok: false, error: 'command not found' });
  }
  const ok = req.body?.ok !== false;
  const now = Date.now();
  db.prepare(`UPDATE commands SET status = ?, ack_at = ?, result = ? WHERE id = ?`).run(
    ok ? 'acked' : 'failed',
    now,
    JSON.stringify(req.body?.result || {}),
    id
  );
  db.prepare(`UPDATE devices SET last_seen_at = ?, status = 'online' WHERE id = ?`).run(
    now,
    req.device.id
  );
  sse.broadcast('admin', 'command', {
    id,
    deviceId: req.device.id,
    cmd: command.cmd,
    status: ok ? 'acked' : 'failed',
  });
  res.json({ ok: true });
});

// 设备收到 new_order 后，回传该订单占用的箱格（卡号 1/2/3）
app.post('/api/v1/device/orders/:id/slot', deviceAuth, (req, res) => {
  const id = Number(req.params.id);
  const order = db
    .prepare('SELECT id, order_no, status, rider_id, device_id FROM orders WHERE id = ?')
    .get(id);
  if (!order || order.device_id !== req.device.id) {
    return res.status(404).json({ ok: false, error: 'order not found' });
  }
  const slot = num(req.body?.slot, null);
  if (slot === null || !Number.isInteger(slot) || slot < 1 || slot > 3) {
    return res.status(400).json({ ok: false, error: 'slot must be 1, 2 or 3' });
  }
  db.prepare('UPDATE orders SET slot_no = ? WHERE id = ?').run(slot, id);
  const payload = {
    id,
    order_no: order.order_no,
    status: order.status,
    slot_no: slot,
    deviceId: order.device_id,
    riderId: order.rider_id,
  };
  sse.broadcast('admin', 'order', payload);
  notifyRider(order.rider_id, 'order', payload);
  res.json({ ok: true, orderId: id, slot });
});

app.post('/api/v1/device/alarm', deviceAuth, (req, res) => {
  const device = req.device;
  const body = req.body || {};
  const allowed = ['unsafe', 'sos', 'other'];
  const type = allowed.includes(body.type) ? body.type : 'unsafe';
  const detail = String(body.detail || '').slice(0, 200);
  const now = Date.now();
  const info = db
    .prepare(`INSERT INTO events (device_id, type, data, created_at) VALUES (?, ?, ?, ?)`)
    .run(device.id, type, JSON.stringify({ detail }), now);
  if (type === 'unsafe' || type === 'sos') {
    db.prepare(
      `INSERT INTO devices_latest (device_id, safe, updated_at) VALUES (?, 0, ?)
       ON CONFLICT(device_id) DO UPDATE SET safe = 0, updated_at = excluded.updated_at`
    ).run(device.id, now);
  }
  const payload = {
    id: Number(info.lastInsertRowid),
    deviceId: device.id,
    deviceName: device.name,
    type,
    detail,
    createdAt: now,
  };
  sse.broadcast('admin', 'event', payload);
  notifyRider(device.rider_id, 'event', payload);
  res.json({ ok: true, eventId: Number(info.lastInsertRowid) });
});

app.get('/api/v1/device/me', deviceAuth, (req, res) => {
  const device = req.device;
  const activeOrder =
    db
      .prepare(
        `SELECT id, order_no, dest_lat, dest_lng, dest_address, status
         FROM orders WHERE device_id = ? AND status IN ('assigned','arriving')
         ORDER BY created_at ASC LIMIT 1`
      )
      .get(device.id) || null;
  res.json({
    ok: true,
    data: {
      id: device.id,
      name: device.name,
      status: device.status,
      riderId: device.rider_id,
      activeOrder,
      deliveryRadiusM: DELIVERY_RADIUS_M,
      serverTime: Date.now(),
    },
  });
});

// ---------------------------------------------------------------- housekeeping
setInterval(() => {
  const now = Date.now();
  db.prepare(
    `UPDATE commands SET status = 'expired' WHERE status = 'queued' AND expires_at IS NOT NULL AND expires_at <= ?`
  ).run(now);
  const stale = db
    .prepare(`SELECT id, name, rider_id, last_seen_at FROM devices WHERE status = 'online' AND (last_seen_at IS NULL OR last_seen_at < ?)`)
    .all(now - OFFLINE_AFTER_MS);
  for (const device of stale) {
    db.prepare(`UPDATE devices SET status = 'offline' WHERE id = ?`).run(device.id);
    sse.broadcast('admin', 'device', {
      id: device.id,
      name: device.name,
      status: 'offline',
      lat: null,
      lng: null,
      safe: null,
      ts: now,
    });
  }
}, 5000);

setInterval(() => {
  const cutoff = Date.now() - RETENTION_DAYS * 24 * 3600 * 1000;
  db.prepare('DELETE FROM telemetry WHERE ts < ?').run(cutoff);
}, 3600 * 1000);

// ---------------------------------------------------------------- static & errors
app.use(express.static(path.join(__dirname, 'public'), { extensions: ['html'], maxAge: 0 }));

app.use((req, res) => {
  if (req.path.startsWith('/api/')) {
    return res.status(404).json({ code: 404, msg: '接口不存在' });
  }
  return res.status(404).send('Not Found');
});

app.use((err, req, res, next) => {
  console.error('[error]', err.message);
  if (res.headersSent) return next(err);
  res.status(500).json({ code: 500, msg: '服务器内部错误' });
});

app.listen(PORT, '127.0.0.1', () => {
  console.log(`[iot-admin] listening on 127.0.0.1:${PORT}`);
});
