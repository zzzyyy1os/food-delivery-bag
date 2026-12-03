import { api, fmtTime, fmtAgo, escapeHtml, toast, openSse, loadAmap, haversine, wgs84ToGcj02, gcj02ToWgs84 } from '/common.js';

const $ = (id) => document.getElementById(id);

const state = {
  amap: null,
  amapInfo: { key: '', securityCode: '' },
  map: null,
  marker: null,
  destMarker: null,
  pickMap: null,
  pickMarker: null,
  picked: null,
  device: null,
  activeOrder: null,
  orders: [],
  alertEventId: null,
  maxActiveOrders: 0,
  sseOnline: false,
  timer: null,
};

const STATUS_LABEL = {
  assigned: '已分配',
  arriving: '即将送达',
  delivered: '已送达',
  cancelled: '已取消',
};

async function boot() {
  let me;
  try {
    me = await api('/api/rider/me');
  } catch {
    return;
  }
  $('riderName').textContent = me.data.name;
  state.maxActiveOrders = Number(me.data.maxActiveOrders) || 0;
  try {
    const cfg = await api('/api/amap-config');
    state.amapInfo = cfg.data || {};
  } catch {
    /* optional */
  }
  bindUi();
  await ensureMap();
  await Promise.all([loadDevice(), loadOrders()]);
  connectSse();
  state.timer = setInterval(() => {
    if (!document.hidden) refresh();
  }, 10000);
}

function bindUi() {
  $('logoutBtn').addEventListener('click', async () => {
    await fetch('/api/rider/logout', { method: 'POST' });
    location.href = '/rider/login.html';
  });
  $('newOrderBtn').addEventListener('click', openSheet);
  $('cancelOrderBtn').addEventListener('click', closeSheet);
  $('submitOrderBtn').addEventListener('click', submitOrder);
  $('sheetMask').addEventListener('click', (event) => {
    if (event.target === $('sheetMask')) closeSheet();
  });
  $('alertClose').addEventListener('click', () => {
    $('alertMask').hidden = true;
  });
  $('alertAck').addEventListener('click', ackAlert);
}

async function refresh() {
  await Promise.all([loadDevice(), loadOrders()]);
}

// ------------------------------------------------------------------ map
async function ensureMap() {
  try {
    const AMap = await loadAmap(state.amapInfo.key, state.amapInfo.securityCode);
    state.amap = AMap;
    state.map = new AMap.Map('map', { zoom: 16, center: [114.3055, 30.5928], viewMode: '2D' });
    state.map.addControl(new AMap.Scale());
    state.marker = new AMap.Marker({ position: [114.3055, 30.5928], anchor: 'bottom-center' });
    state.marker.setMap(state.map);
    return true;
  } catch (err) {
    $('mapFallback').hidden = false;
    $('mapFallbackText').textContent = `${err.message}。位置信息仍会以文字显示。`;
    return false;
  }
}

function updateMainMap() {
  if (!state.map) return;
  const device = state.device;
  if (device && device.lat != null && device.lng != null) {
    const gcj = wgs84ToGcj02(device.lng, device.lat);
    state.marker.setPosition([gcj.lng, gcj.lat]);
    state.map.setCenter([gcj.lng, gcj.lat]);
    const order = state.activeOrder;
    if (order && order.dest_lat != null) {
      const destGcj = wgs84ToGcj02(order.dest_lng, order.dest_lat);
      if (!state.destMarker) {
        state.destMarker = new AMap.Marker({
          position: [destGcj.lng, destGcj.lat],
          anchor: 'bottom-center',
          content: '<div class="dest-pin">目的地</div>',
          zIndex: 110,
        });
        state.destMarker.setMap(state.map);
      } else {
        state.destMarker.setPosition([destGcj.lng, destGcj.lat]);
        state.destMarker.setMap(state.map);
      }
      state.map.setFitView([state.marker, state.destMarker], false, [50, 50, 50, 50]);
    } else if (state.destMarker) {
      state.destMarker.setMap(null);
    }
  }
}

function initPickMap() {
  if (!state.amap || state.pickMap) return;
  const center = state.device && state.device.lat != null
    ? (() => {
        const gcj = wgs84ToGcj02(state.device.lng, state.device.lat);
        return [gcj.lng, gcj.lat];
      })()
    : [114.3055, 30.5928];
  state.pickMap = new state.amap.Map('pickMap', { zoom: 16, center, viewMode: '2D' });
  state.pickMarker = new state.amap.Marker({ position: center, anchor: 'bottom-center' });
  state.pickMarker.setMap(state.pickMap);
  state.pickMap.on('click', (event) => {
    const lng = event.lnglat.getLng();
    const lat = event.lnglat.getLat();
    state.picked = { lng, lat };
    state.pickMarker.setPosition([lng, lat]);
    $('pickHint').textContent = `已选择：${lng.toFixed(6)}, ${lat.toFixed(6)}`;
  });
}

// ------------------------------------------------------------------ data
async function loadDevice() {
  try {
    const res = await api('/api/rider/device');
    state.device = res.data.device;
    state.activeOrder = res.data.activeOrder;
    renderDevice();
    updateMainMap();
  } catch (err) {
    toast(err.message, true);
  }
}

async function loadOrders() {
  try {
    const res = await api('/api/rider/orders');
    state.orders = res.data;
    renderOrders();
  } catch (err) {
    toast(err.message, true);
  }
}

function renderDevice() {
  const device = state.device;
  if (!device) {
    $('deviceName').textContent = '未绑定外卖箱';
    $('statusDot').className = 'dot offline';
    $('statusText').textContent = '请联系管理员绑定设备';
    $('lastSeen').textContent = '--';
    $('activeStatus').textContent = '';
    $('activeOrder').innerHTML = '<span style="color:var(--muted)">尚未绑定外卖箱，无法提交订单</span>';
    return;
  }
  const online = device.status === 'online';
  $('deviceName').textContent = device.name;
  $('statusDot').className = `dot ${online ? 'online' : 'offline'}`;
  $('statusText').textContent = online ? '在线' : '离线';
  $('lastSeen').textContent = `最近上报 ${fmtAgo(device.last_seen_at)}`;

  const safeBadge = $('safeText');
  if (device.safe === 0) {
    safeBadge.hidden = false;
    safeBadge.className = 'badge unsafe';
    safeBadge.textContent = '不安全';
  } else if (device.safe === 1) {
    safeBadge.hidden = false;
    safeBadge.className = 'badge online';
    safeBadge.textContent = '安全';
  } else {
    safeBadge.hidden = true;
  }

  const order = state.activeOrder;
  if (!order) {
    $('activeStatus').textContent = '';
    $('activeOrder').innerHTML = '<span style="color:var(--muted)">暂无进行中的订单</span>';
    return;
  }
  const distance =
    device.lat != null && device.lng != null
      ? Math.round(haversine(device.lng, device.lat, order.dest_lng, order.dest_lat))
      : null;
  $('activeStatus').innerHTML = `<span class="badge ${order.status}">${STATUS_LABEL[order.status] || order.status}</span>`;
  $('activeOrder').innerHTML = `
    <div style="display:flex;align-items:center;gap:8px;margin-bottom:6px;flex-wrap:wrap">
      <span style="font-size:15px;font-weight:600;color:var(--text)">${escapeHtml(order.order_no)}</span>
      ${order.slot_no
        ? `<span class="slot-tag big">卡 ${order.slot_no}</span>`
        : '<span class="slot-tag pending">卡号待设备回传</span>'}
    </div>
    <div>目的地：${escapeHtml(order.dest_address || `${order.dest_lng.toFixed(5)}, ${order.dest_lat.toFixed(5)}`)}</div>
    <div style="margin-top:4px">${distance != null ? `距目的地约 <strong style="color:var(--accent)">${distance}</strong> 米` : '等待设备上报位置'}</div>
  `;
}

function renderOrders() {
  const list = $('orderList');
  const active = activeCount();
  $('orderCount').textContent =
    state.maxActiveOrders > 0
      ? `进行中 ${active} / 上限 ${state.maxActiveOrders}`
      : `${state.orders.length} 单`;
  if (!state.orders.length) {
    list.innerHTML = '<div class="empty">暂无订单</div>';
    return;
  }
  list.innerHTML = state.orders
    .map(
      (order) => `<div class="order-item">
        <div class="row1">
          <div class="row1-left">
            <span class="no">${escapeHtml(order.order_no)}</span>
            ${order.slot_no
              ? `<span class="slot-tag">卡 ${order.slot_no}</span>`
              : order.status === 'assigned' || order.status === 'arriving'
                ? '<span class="slot-tag pending">卡号待回传</span>'
                : ''}
          </div>
          <span class="badge ${order.status}">${STATUS_LABEL[order.status] || order.status}</span>
        </div>
        <div class="meta">
          目的地：${escapeHtml(order.dest_address || `${order.dest_lng.toFixed(5)}, ${order.dest_lat.toFixed(5)}`)}<br />
          提交：${fmtTime(order.created_at)}${order.delivered_at ? ` · 送达：${fmtTime(order.delivered_at)}` : ''}
          ${order.note ? `<br />备注：${escapeHtml(order.note)}` : ''}
        </div>
      </div>`
    )
    .join('');
}

// ------------------------------------------------------------------ order sheet
function activeCount() {
  return state.orders.filter((o) => o.status === 'assigned' || o.status === 'arriving').length;
}

function atLimit() {
  return state.maxActiveOrders > 0 && activeCount() >= state.maxActiveOrders;
}

function openSheet() {
  if (!state.device) {
    toast('尚未绑定外卖箱，请联系管理员', true);
    return;
  }
  if (atLimit()) {
    toast(`进行中订单已达上限（${state.maxActiveOrders} 单），请先完成配送`, true);
    return;
  }
  $('sheetMask').hidden = false;
  $('orderNo').value = '';
  $('destAddress').value = '';
  $('note').value = '';
  state.picked = null;
  $('pickHint').textContent = '在地图上点击选择目的地';
  initPickMap();
  if (state.pickMap) setTimeout(() => state.pickMap.resize(), 80);
}

function closeSheet() {
  $('sheetMask').hidden = true;
}

async function submitOrder() {
  const picked = state.picked;
  if (!picked) {
    toast('请先在地图上选择目的地', true);
    return;
  }
  const wgs = gcj02ToWgs84(picked.lng, picked.lat);
  const body = {
    order_no: $('orderNo').value.trim(),
    dest: { lat: wgs.lat, lng: wgs.lng },
    address: $('destAddress').value.trim(),
    note: $('note').value.trim(),
  };
  $('submitOrderBtn').disabled = true;
  try {
    await api('/api/rider/orders', { method: 'POST', body: JSON.stringify(body) });
    toast('外卖单已提交，已通知外卖箱');
    closeSheet();
    await refresh();
  } catch (err) {
    toast(err.message, true);
  } finally {
    $('submitOrderBtn').disabled = false;
  }
}

// ------------------------------------------------------------------ alerts
function showAlert(payload) {
  state.alertEventId = payload.id || null;
  $('alertTitle').textContent = payload.type === 'unsafe' ? '外卖箱存在安全风险' : '外卖箱异常';
  $('alertText').textContent = payload.detail || '设备上报不安全状态，请立即查看。';
  $('alertMeta').textContent = `${payload.deviceName || ''} · ${fmtTime(payload.createdAt || Date.now())}`;
  $('alertMask').hidden = false;
  try {
    const ctx = new (window.AudioContext || window.webkitAudioContext)();
    const osc = ctx.createOscillator();
    const gain = ctx.createGain();
    osc.connect(gain);
    gain.connect(ctx.destination);
    osc.frequency.value = 880;
    gain.gain.value = 0.08;
    osc.start();
    setTimeout(() => {
      osc.stop();
      ctx.close();
    }, 600);
  } catch {
    /* audio optional */
  }
}

async function ackAlert() {
  if (!state.alertEventId) {
    $('alertMask').hidden = true;
    return;
  }
  try {
    await api(`/api/rider/events/${state.alertEventId}/ack`, { method: 'POST' });
    toast('已确认告警');
  } catch (err) {
    toast(err.message, true);
  }
  $('alertMask').hidden = true;
}

// ------------------------------------------------------------------ SSE
function connectSse() {
  openSse('/api/rider/stream', {
    onStatus(status) {
      state.sseOnline = status === 'online';
      $('sseDot').className = `dot ${status}`;
    },
    device(payload) {
      if (!state.device || state.device.id !== payload.id) return;
      state.device.status = payload.status;
      state.device.last_seen_at = payload.ts;
      state.device.lat = payload.lat;
      state.device.lng = payload.lng;
      state.device.safe = payload.safe;
      renderDevice();
      updateMainMap();
    },
    order() {
      loadDevice();
      loadOrders();
    },
    order_cancelled() {
      loadDevice();
      loadOrders();
    },
    event(payload) {
      if (payload.type === 'unsafe' || payload.type === 'sos') {
        showAlert(payload);
        loadDevice();
      }
      if (payload.type === 'offline') {
        loadDevice();
      }
    },
  });
}

boot();
