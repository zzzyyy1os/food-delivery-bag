import { api, fmtTime, fmtAgo, escapeHtml, toast, openSse, loadAmap, wgs84ToGcj02, copyText } from '/common.js';

const $ = (id) => document.getElementById(id);

const state = {
  amap: null,
  amapInfo: { key: '', securityCode: '' },
  map: null,
  marker: null,
  destMarker: null,
  devices: [],
  riders: [],
  orders: [],
  events: [],
  selectedDevice: null,
  sse: null,
  refreshTimer: null,
};

const STATUS_LABEL = {
  assigned: '已分配',
  arriving: '即将送达',
  delivered: '已送达',
  cancelled: '已取消',
};

const EVENT_LABEL = {
  unsafe: '不安全',
  sos: '紧急求助',
  offline: '设备离线',
  other: '其他',
};

// ------------------------------------------------------------------ boot
async function boot() {
  try {
    const me = await api('/api/admin/me');
    $('whoami').textContent = `管理员：${me.data.username}`;
  } catch {
    return;
  }
  bindUi();
  try {
    const cfg = await api('/api/amap-config');
    state.amapInfo = cfg.data || {};
  } catch {
    /* map optional */
  }
  await refreshAll();
  connectSse();
  state.refreshTimer = setInterval(() => {
    if (!document.hidden) refreshAll(true);
  }, 10000);
}

function bindUi() {
  $('tabs').addEventListener('click', (event) => {
    const btn = event.target.closest('.tab');
    if (!btn) return;
    switchView(btn.dataset.view);
  });
  document.addEventListener('click', (event) => {
    const goto = event.target.closest('[data-goto]');
    if (goto) switchView(goto.dataset.goto);
  });

  $('logoutBtn').addEventListener('click', async () => {
    await fetch('/api/admin/logout', { method: 'POST' });
    location.href = '/admin/login.html';
  });

  $('passwordBtn').addEventListener('click', openPasswordModal);
  $('newDeviceBtn').addEventListener('click', openNewDeviceModal);
  $('newRiderBtn').addEventListener('click', openNewRiderModal);
  $('orderFilter').addEventListener('change', () => loadOrders());

  $('deviceRows').addEventListener('click', onDeviceAction);
  $('riderRows').addEventListener('click', onRiderAction);
  $('orderRows').addEventListener('click', onOrderAction);
  $('eventRows').addEventListener('click', onEventAction);

  $('orderSelectAll').addEventListener('change', (event) => {
    document.querySelectorAll('.order-check').forEach((box) => {
      box.checked = event.target.checked;
    });
  });
  $('eventSelectAll').addEventListener('change', (event) => {
    document.querySelectorAll('.event-check').forEach((box) => {
      box.checked = event.target.checked;
    });
  });
  $('deleteOrdersBtn').addEventListener('click', () => bulkDelete('orders'));
  $('deleteEventsBtn').addEventListener('click', () => bulkDelete('events'));

  $('modalMask').addEventListener('click', (event) => {
    if (event.target === $('modalMask')) closeModal();
  });
}

function switchView(name) {
  document.querySelectorAll('.tab').forEach((tab) => {
    tab.classList.toggle('active', tab.dataset.view === name);
  });
  document.querySelectorAll('.view').forEach((view) => {
    view.classList.toggle('active', view.id === `view-${name}`);
  });
  if (name === 'devices' && state.selectedDevice) {
    setTimeout(() => state.map && state.map.resize(), 60);
  }
}

// ------------------------------------------------------------------ data
async function refreshAll(silent = false) {
  try {
    const [stats, devices, riders, orders, events] = await Promise.all([
      api('/api/admin/stats'),
      api('/api/admin/devices'),
      api('/api/admin/riders'),
      api(`/api/admin/orders?status=${encodeURIComponent($('orderFilter').value)}`),
      api('/api/admin/events?limit=100'),
    ]);
    renderStats(stats.data);
    state.devices = devices.data;
    state.riders = riders.data;
    state.orders = orders.data;
    state.events = events.data;
    renderDevices();
    renderRiders();
    renderOrders();
    renderEvents();
  } catch (err) {
    if (!silent) toast(err.message, true);
  }
}

async function loadOrders() {
  try {
    const res = await api(
      `/api/admin/orders?status=${encodeURIComponent($('orderFilter').value)}`
    );
    state.orders = res.data;
    renderOrders();
  } catch (err) {
    toast(err.message, true);
  }
}

function renderStats(data) {
  $('statDevicesOnline').textContent = data.devicesOnline;
  $('statDevicesTotal').textContent = data.devicesTotal;
  $('statActiveOrders').textContent = data.activeOrders;
  $('statDeliveredToday').textContent = data.deliveredToday;
  $('statDeliveredTotal').textContent = data.deliveredTotal;
  $('statUnacked').textContent = data.unackedEvents;
  const badge = $('eventBadge');
  badge.hidden = !data.unackedEvents;
  badge.textContent = data.unackedEvents;
}

function renderDevices() {
  const body = $('deviceRows');
  if (!state.devices.length) {
    body.innerHTML = '<tr><td colspan="6" class="empty">暂无设备</td></tr>';
    return;
  }
  body.innerHTML = state.devices
    .map(
      (d) => `<tr>
        <td><strong>${escapeHtml(d.name)}</strong></td>
        <td><span class="badge ${d.status === 'online' ? 'online' : 'offline'}">${d.status === 'online' ? '在线' : '离线'}</span></td>
        <td>${d.rider_name ? escapeHtml(d.rider_name) : '<span class="muted">未绑定</span>'}</td>
        <td>${fmtAgo(d.updated_at || d.last_seen_at)}</td>
        <td class="muted">${escapeHtml(d.key_prefix)}…</td>
        <td>
          <button class="btn-ghost btn-sm" data-action="edit" data-id="${d.id}">编辑</button>
          <button class="btn-ghost btn-sm" data-action="detail" data-id="${d.id}">详情</button>
          <button class="btn-ghost btn-sm" data-action="rotate" data-id="${d.id}">换 Key</button>
          <button class="btn-ghost btn-sm" data-action="delete" data-id="${d.id}">删除</button>
        </td>
      </tr>`
    )
    .join('');
}

function renderRiders() {
  const body = $('riderRows');
  if (!state.riders.length) {
    body.innerHTML = '<tr><td colspan="7" class="empty">暂无骑手</td></tr>';
    return;
  }
  body.innerHTML = state.riders
    .map(
      (r) => `<tr>
        <td><strong>${escapeHtml(r.name)}</strong></td>
        <td>${r.phone ? escapeHtml(r.phone) : '<span class="muted">--</span>'}</td>
        <td>${r.device_name ? `${escapeHtml(r.device_name)} <span class="badge ${r.device_status === 'online' ? 'online' : 'offline'}">${r.device_status === 'online' ? '在线' : '离线'}</span>` : '<span class="muted">未绑定</span>'}</td>
        <td>${r.max_active_orders > 0 ? `${r.max_active_orders} 单` : '不限'}</td>
        <td class="muted">${
          r.invite_code
            ? `<code style="font-size:13px;color:var(--text)">${escapeHtml(r.invite_code)}</code>
               <button class="btn-ghost btn-sm" data-action="copy-invite" data-code="${escapeHtml(r.invite_code)}">复制</button>`
            : '<span>未保存（点「重置邀请码」生成）</span>'
        }</td>
        <td>${fmtAgo(r.last_login_at)}</td>
        <td>
          <button class="btn-ghost btn-sm" data-action="edit" data-id="${r.id}">编辑</button>
          <button class="btn-ghost btn-sm" data-action="invite" data-id="${r.id}">重置邀请码</button>
          <button class="btn-ghost btn-sm" data-action="bind" data-id="${r.id}">绑定设备</button>
          <button class="btn-ghost btn-sm" data-action="delete" data-id="${r.id}">删除</button>
        </td>
      </tr>`
    )
    .join('');
}

function renderOrders() {
  const body = $('orderRows');
  if (!state.orders.length) {
    body.innerHTML = '<tr><td colspan="10" class="empty">暂无订单</td></tr>';
    return;
  }
  body.innerHTML = state.orders
    .map(
      (o) => `<tr>
        <td><input type="checkbox" class="order-check" value="${o.id}" /></td>
        <td><strong>${escapeHtml(o.order_no)}</strong></td>
        <td>${escapeHtml(o.rider_name || '--')}</td>
        <td>${escapeHtml(o.device_name || '--')}</td>
        <td>${o.slot_no ? `<span class="slot-tag">卡 ${o.slot_no}</span>` : '<span style="color:var(--muted)">--</span>'}</td>
        <td class="wrap">${escapeHtml(o.dest_address || `${o.dest_lng.toFixed(5)}, ${o.dest_lat.toFixed(5)}`)}</td>
        <td><span class="badge ${o.status}">${STATUS_LABEL[o.status] || o.status}</span></td>
        <td>${fmtTime(o.created_at)}</td>
        <td>${o.delivered_at ? `${fmtTime(o.delivered_at)}${o.delivered_distance_m != null ? ` · ${Math.round(o.delivered_distance_m)}m` : ''}` : '--'}</td>
        <td>${
          o.status === 'delivered' || o.status === 'cancelled'
            ? ''
            : `<button class="btn-ghost btn-sm" data-action="deliver" data-id="${o.id}">送达</button>
               <button class="btn-ghost btn-sm" data-action="cancel" data-id="${o.id}">取消</button>`
        }</td>
      </tr>`
    )
    .join('');
}

function renderEvents() {
  const rows = state.events;
  const overview = $('overviewEvents');
  const recent = rows.slice(0, 5);
  overview.innerHTML = recent.length
    ? recent
        .map(
          (e) => `<tr>
            <td>${fmtTime(e.created_at)}</td>
            <td>${escapeHtml(e.device_name || '--')}</td>
            <td><span class="badge ${e.type === 'offline' ? 'offline' : 'unsafe'}">${EVENT_LABEL[e.type] || e.type}</span></td>
            <td class="wrap">${escapeHtml(eventDetail(e))}</td>
            <td>${e.acknowledged_at ? '已确认' : '待处理'}</td>
          </tr>`
        )
        .join('')
    : '<tr><td colspan="5" class="empty">暂无告警</td></tr>';

  const body = $('eventRows');
  body.innerHTML = rows.length
    ? rows
        .map(
          (e) => `<tr>
            <td><input type="checkbox" class="event-check" value="${e.id}" /></td>
            <td>${fmtTime(e.created_at)}</td>
            <td>${escapeHtml(e.device_name || '--')}</td>
            <td><span class="badge ${e.type === 'offline' ? 'offline' : 'unsafe'}">${EVENT_LABEL[e.type] || e.type}</span></td>
            <td class="wrap">${escapeHtml(eventDetail(e))}</td>
            <td>${e.acknowledged_at ? `已确认（${e.acknowledged_by || ''}）` : '待处理'}</td>
            <td>${
              e.acknowledged_at
                ? ''
                : `<button class="btn-ghost btn-sm" data-action="ack" data-id="${e.id}">确认</button>`
            }</td>
          </tr>`
        )
        .join('')
    : '<tr><td colspan="7" class="empty">暂无告警</td></tr>';
}

function eventDetail(e) {
  try {
    const data = JSON.parse(e.data || '{}');
    return data.detail || (data.lastSeenAt ? `最后上报 ${fmtTime(data.lastSeenAt)}` : '');
  } catch {
    return '';
  }
}

// ------------------------------------------------------------------ actions
async function onDeviceAction(event) {
  const btn = event.target.closest('button[data-action]');
  if (!btn) return;
  const id = Number(btn.dataset.id);
  const device = state.devices.find((d) => d.id === id);
  if (!device) return;

  if (btn.dataset.action === 'edit') {
    openEditDeviceModal(device);
    return;
  }
  if (btn.dataset.action === 'detail') {
    openDeviceDetail(device);
    return;
  }
  if (btn.dataset.action === 'rotate') {
    if (!confirm(`确定给「${device.name}」重置 API Key？旧 Key 立即失效。`)) return;
    try {
      const res = await api(`/api/admin/devices/${id}/rotate-key`, { method: 'POST' });
      showSecret('新的设备 Key', res.data.apiKey, '请立即更新设备固件中的 Key，关闭后不再显示。');
      refreshAll();
    } catch (err) {
      toast(err.message, true);
    }
    return;
  }
  if (btn.dataset.action === 'delete') {
    if (!confirm(`确定删除设备「${device.name}」？相关上报数据将保留但不再显示。`)) return;
    try {
      await api(`/api/admin/devices/${id}`, { method: 'DELETE' });
      if (state.selectedDevice === id) {
        state.selectedDevice = null;
        $('deviceDetail').hidden = true;
      }
      toast('设备已删除');
      refreshAll();
    } catch (err) {
      toast(err.message, true);
    }
  }
}

async function onRiderAction(event) {
  const btn = event.target.closest('button[data-action]');
  if (!btn) return;

  if (btn.dataset.action === 'copy-invite') {
    if (copyText(btn.dataset.code)) {
      toast('邀请码已复制');
    } else {
      toast('复制失败，请手动选中复制', true);
    }
    return;
  }

  const id = Number(btn.dataset.id);
  const rider = state.riders.find((r) => r.id === id);
  if (!rider) return;

  if (btn.dataset.action === 'edit') {
    openEditRiderModal(rider);
    return;
  }

  if (btn.dataset.action === 'invite') {
    if (!confirm(`确定给「${rider.name}」重置邀请码？旧邀请码立即失效。`)) return;
    try {
      const res = await api(`/api/admin/riders/${id}/rotate-invite`, { method: 'POST' });
      showSecret('新的骑手邀请码', res.data.inviteCode, '请把邀请码发给骑手，关闭后不再显示。');
      refreshAll();
    } catch (err) {
      toast(err.message, true);
    }
    return;
  }
  if (btn.dataset.action === 'bind') {
    openBindDeviceModal(rider);
    return;
  }
  if (btn.dataset.action === 'delete') {
    if (!confirm(`确定删除骑手「${rider.name}」？`)) return;
    try {
      await api(`/api/admin/riders/${id}`, { method: 'DELETE' });
      toast('骑手已删除');
      refreshAll();
    } catch (err) {
      toast(err.message, true);
    }
  }
}

async function bulkDelete(kind) {
  const selector = kind === 'orders' ? '.order-check' : '.event-check';
  const ids = [...document.querySelectorAll(`${selector}:checked`)].map((box) => Number(box.value));
  if (!ids.length) {
    toast(kind === 'orders' ? '请先勾选要删除的订单' : '请先勾选要删除的记录', true);
    return;
  }
  const label = kind === 'orders' ? '订单' : '告警记录';
  if (!confirm(`确定删除选中的 ${ids.length} 条${label}？删除后不可恢复。`)) return;
  try {
    const res = await api(`/api/admin/${kind}/bulk-delete`, {
      method: 'POST',
      body: JSON.stringify({ ids }),
    });
    toast(`已删除 ${res.data.deleted} 条`);
    refreshAll();
  } catch (err) {
    toast(err.message, true);
  }
}

async function onOrderAction(event) {
  const btn = event.target.closest('button[data-action]');
  if (!btn) return;
  const id = btn.dataset.id;

  if (btn.dataset.action === 'cancel') {
    if (!confirm('确定取消这个订单？')) return;
    try {
      await api(`/api/admin/orders/${id}/cancel`, { method: 'POST' });
      toast('订单已取消');
      refreshAll();
    } catch (err) {
      toast(err.message, true);
    }
    return;
  }

  if (btn.dataset.action === 'deliver') {
    if (!confirm('手动标记为已送达？会向外卖箱下发送达指令（用于测试提示音）。')) return;
    try {
      await api(`/api/admin/orders/${id}/deliver`, { method: 'POST' });
      toast('已标记送达，设备下次上报（5 秒内）会收到指令');
      refreshAll();
    } catch (err) {
      toast(err.message, true);
    }
  }
}

async function onEventAction(event) {
  const btn = event.target.closest('button[data-action="ack"]');
  if (!btn) return;
  try {
    await api(`/api/admin/events/${btn.dataset.id}/ack`, { method: 'POST' });
    toast('已确认，设备下次轮询会收到确认指令');
    refreshAll();
  } catch (err) {
    toast(err.message, true);
  }
}

// ------------------------------------------------------------------ device detail
async function openDeviceDetail(device) {
  state.selectedDevice = device.id;
  $('deviceDetail').hidden = false;
  $('detailTitle').textContent = `设备详情 · ${device.name}`;
  switchView('devices');
  await loadDeviceLatest(device.id);
  await ensureMap();
  updateMapPosition();
  $('deviceDetail').scrollIntoView({ behavior: 'smooth', block: 'start' });
}

async function loadDeviceLatest(id) {
  try {
    const res = await api(`/api/admin/devices/${id}/latest`);
    const { device, latest, activeOrder } = res.data;
    const lat = latest?.lat;
    const lng = latest?.lng;
    const safe = latest?.safe;
    $('detailKv').innerHTML = `
      <span>状态</span><strong><span class="badge ${device.status === 'online' ? 'online' : 'offline'}">${device.status === 'online' ? '在线' : '离线'}</span></strong>
      <span>最近上报</span><strong>${fmtAgo(device.last_seen_at)}</strong>
      <span>经纬度</span><strong>${lat != null && lng != null ? `${lng.toFixed(6)}, ${lat.toFixed(6)}` : '--'}</strong>
      <span>安全状态</span><strong>${safe === 1 ? '安全' : safe === 0 ? '<span style="color:var(--warn)">不安全</span>' : '--'}</strong>
      <span>当前订单</span><strong>${activeOrder ? `${escapeHtml(activeOrder.order_no)}${activeOrder.slot_no ? ` · 卡 ${activeOrder.slot_no}` : ''} · ${STATUS_LABEL[activeOrder.status] || activeOrder.status}` : '无'}</strong>
    `;
    state.latest = { lat, lng, safe };
    state.activeOrder = activeOrder;
  } catch (err) {
    toast(err.message, true);
  }
}

// ------------------------------------------------------------------ map
async function ensureMap() {
  if (state.map) return true;
  try {
    const AMap = await loadAmap(state.amapInfo.key, state.amapInfo.securityCode);
    state.map = new AMap.Map('map', { zoom: 15, center: [114.3055, 30.5928], viewMode: '2D' });
    state.map.addControl(new AMap.Scale());
    state.marker = new AMap.Marker({ position: [114.3055, 30.5928], anchor: 'bottom-center' });
    state.marker.setMap(state.map);
    return true;
  } catch (err) {
    $('mapFallback').hidden = false;
    $('mapFallbackText').textContent = `${err.message}。经纬度仍可正常查看。`;
    return false;
  }
}

function updateMapPosition() {
  const latest = state.latest;
  if (!state.map || !latest || latest.lat == null || latest.lng == null) return;
  const gcj = wgs84ToGcj02(latest.lng, latest.lat);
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
    state.map.setFitView([state.marker, state.destMarker], false, [60, 60, 60, 60]);
  } else if (state.destMarker) {
    state.destMarker.setMap(null);
  }
}

// ------------------------------------------------------------------ modals
let modalButtons = [];

function showModal({ title, body, buttons, icon = '✓', tone = 'plain' }) {
  $('modalBox').classList.toggle('plain', tone !== 'warning');
  $('modalTitle').textContent = title;
  $('modalBody').innerHTML = body;
  $('modalIcon').textContent = icon;
  const row = $('modalButtons');
  row.innerHTML = '';
  modalButtons = buttons || [];
  modalButtons.forEach((btn, index) => {
    const el = document.createElement('button');
    el.className = btn.danger ? 'btn-danger' : btn.primary ? 'btn-primary' : 'btn-ghost';
    el.textContent = btn.label;
    el.addEventListener('click', () => {
      if (btn.onClick) btn.onClick(index);
      else closeModal();
    });
    row.appendChild(el);
  });
  $('modalMask').hidden = false;
}

function closeModal() {
  $('modalMask').hidden = true;
  $('modalBody').innerHTML = '';
}

// 不安全 / 紧急求助：页面中央的告警弹窗
function showUnsafeAlert(payload) {
  showModal({
    title: payload.type === 'sos' ? '外卖箱紧急求助' : '外卖箱不安全警报',
    icon: '!',
    tone: 'warning',
    body: `
      <p><strong>${escapeHtml(payload.deviceName || '设备')}</strong> 上报${EVENT_LABEL[payload.type] || '异常'}</p>
      ${payload.detail ? `<p>详情：${escapeHtml(payload.detail)}</p>` : ''}
      <p class="modal-meta">${fmtTime(payload.createdAt || Date.now())}</p>
    `,
    buttons: [
      { label: '我知道了' },
      {
        label: '确认告警',
        danger: true,
        onClick: () => ackAlertFromModal(payload.id),
      },
    ],
  });
}

async function ackAlertFromModal(id) {
  closeModal();
  if (!id) return;
  try {
    await api(`/api/admin/events/${id}/ack`, { method: 'POST' });
    toast('已确认，设备下次轮询会收到确认指令');
    refreshAll();
  } catch (err) {
    toast(err.message, true);
  }
}

function showSecret(title, secret, hint) {
  showModal({
    title,
    icon: '🔑',
    body: `<p style="font-size:13px;color:var(--muted);margin-bottom:10px">${escapeHtml(hint)}</p>
      <textarea id="secretBox" readonly style="height:auto;min-height:64px;font-family:ui-monospace,Consolas,monospace">${escapeHtml(secret)}</textarea>`,
    buttons: [
      {
        label: '复制',
        primary: false,
        onClick: () => {
          const box = $('secretBox');
          box.select();
          try {
            document.execCommand('copy');
            toast('已复制到剪贴板');
          } catch {
            toast('请手动复制', true);
          }
        },
      },
      { label: '关闭', primary: true, onClick: closeModal },
    ],
  });
}

function openEditDeviceModal(device) {
  showModal({
    title: '编辑设备',
    icon: '✎',
    body: `<div class="field"><label>设备名称</label>
        <input id="editDeviceName" type="text" maxlength="40" value="${escapeHtml(device.name)}" /></div>`,
    buttons: [
      { label: '取消', onClick: closeModal },
      {
        label: '保存',
        primary: true,
        onClick: async () => {
          const name = ($('editDeviceName')?.value || '').trim();
          if (!name) return toast('请填写设备名称', true);
          try {
            await api(`/api/admin/devices/${device.id}/update`, {
              method: 'POST',
              body: JSON.stringify({ name }),
            });
            toast('设备信息已更新');
            closeModal();
            refreshAll();
          } catch (err) {
            toast(err.message, true);
          }
        },
      },
    ],
  });
}

function openEditRiderModal(rider) {
  showModal({
    title: '编辑骑手',
    icon: '✎',
    body: `<div class="field"><label>骑手姓名</label>
        <input id="editRiderName" type="text" maxlength="40" value="${escapeHtml(rider.name)}" /></div>
      <div class="field"><label>手机号（可选）</label>
        <input id="editRiderPhone" type="tel" maxlength="20" value="${escapeHtml(rider.phone || '')}" /></div>
      <div class="field"><label>进行中订单上限（0 = 不限）</label>
        <input id="editRiderMax" type="number" min="0" max="100" value="${Number(rider.max_active_orders) || 0}" /></div>`,
    buttons: [
      { label: '取消', onClick: closeModal },
      {
        label: '保存',
        primary: true,
        onClick: async () => {
          const name = ($('editRiderName')?.value || '').trim();
          const phone = ($('editRiderPhone')?.value || '').trim();
          const maxActiveOrders = Number($('editRiderMax')?.value ?? 3);
          if (!name) return toast('请填写骑手姓名', true);
          try {
            await api(`/api/admin/riders/${rider.id}/update`, {
              method: 'POST',
              body: JSON.stringify({ name, phone, maxActiveOrders }),
            });
            toast('骑手信息已更新');
            closeModal();
            refreshAll();
          } catch (err) {
            toast(err.message, true);
          }
        },
      },
    ],
  });
}

function openNewDeviceModal() {
  showModal({
    title: '新建设备',
    icon: '＋',
    body: `<div class="field"><label>设备名称</label><input id="newDeviceName" type="text" placeholder="例如：外卖箱-01" maxlength="40" /></div>`,
    buttons: [
      { label: '取消', onClick: closeModal },
      {
        label: '创建',
        primary: true,
        onClick: async () => {
          const name = ($('newDeviceName')?.value || '').trim();
          if (!name) return toast('请填写设备名称', true);
          try {
            const res = await api('/api/admin/devices', {
              method: 'POST',
              body: JSON.stringify({ name }),
            });
            showSecret('设备 Key（只显示一次）', res.data.apiKey, '把这段 Key 写入设备固件的 X-Device-Key 头。');
            refreshAll();
          } catch (err) {
            toast(err.message, true);
          }
        },
      },
    ],
  });
}

function openNewRiderModal() {
  showModal({
    title: '新建骑手',
    icon: '＋',
    body: `<div class="field"><label>骑手姓名</label><input id="newRiderName" type="text" maxlength="40" /></div>
      <div class="field"><label>手机号（可选）</label><input id="newRiderPhone" type="tel" maxlength="20" /></div>
      <div class="field"><label>进行中订单上限（0 = 不限）</label><input id="newRiderMax" type="number" min="0" max="100" value="3" /></div>`,
    buttons: [
      { label: '取消', onClick: closeModal },
      {
        label: '创建',
        primary: true,
        onClick: async () => {
          const name = ($('newRiderName')?.value || '').trim();
          const phone = ($('newRiderPhone')?.value || '').trim();
          const maxActiveOrders = Number($('newRiderMax')?.value ?? 3);
          if (!name) return toast('请填写骑手姓名', true);
          try {
            const res = await api('/api/admin/riders', {
              method: 'POST',
              body: JSON.stringify({ name, phone, maxActiveOrders }),
            });
            showSecret('骑手邀请码（只显示一次）', res.data.inviteCode, '把邀请码发给骑手，用于登录手机端。');
            refreshAll();
          } catch (err) {
            toast(err.message, true);
          }
        },
      },
    ],
  });
}

function openBindDeviceModal(rider) {
  const options = state.devices
    .map(
      (d) =>
        `<option value="${d.id}" ${d.id === rider.device_id ? 'selected' : ''}>${escapeHtml(d.name)}（${d.status === 'online' ? '在线' : '离线'}）</option>`
    )
    .join('');
  showModal({
    title: `为「${rider.name}」绑定外卖箱`,
    icon: '🔗',
    body: `<div class="field"><label>选择设备</label>
        <select id="bindDeviceSelect"><option value="">不绑定</option>${options}</select></div>`,
    buttons: [
      { label: '取消', onClick: closeModal },
      {
        label: '保存',
        primary: true,
        onClick: async () => {
          const value = $('bindDeviceSelect').value;
          try {
            await api(`/api/admin/riders/${rider.id}/bind-device`, {
              method: 'POST',
              body: JSON.stringify({ deviceId: value ? Number(value) : null }),
            });
            toast('绑定已更新');
            closeModal();
            refreshAll();
          } catch (err) {
            toast(err.message, true);
          }
        },
      },
    ],
  });
}

function openPasswordModal() {
  showModal({
    title: '修改密码',
    icon: '🔒',
    body: `<div class="field"><label>原密码</label><input id="oldPassword" type="password" /></div>
      <div class="field"><label>新密码（至少 6 位）</label><input id="newPassword" type="password" /></div>`,
    buttons: [
      { label: '取消', onClick: closeModal },
      {
        label: '保存',
        primary: true,
        onClick: async () => {
          try {
            await api('/api/admin/password', {
              method: 'POST',
              body: JSON.stringify({
                oldPassword: $('oldPassword').value,
                newPassword: $('newPassword').value,
              }),
            });
            toast('密码已更新');
            closeModal();
          } catch (err) {
            toast(err.message, true);
          }
        },
      },
    ],
  });
}

// ------------------------------------------------------------------ SSE
function connectSse() {
  state.sse = openSse('/api/admin/stream', {
    onStatus(status) {
      $('sseDot').className = `dot ${status}`;
      $('sseText').textContent = status === 'online' ? '实时连接' : '重连中';
    },
    device(payload) {
      const device = state.devices.find((d) => d.id === payload.id);
      if (device) {
        device.status = payload.status;
        device.updated_at = payload.ts;
        device.last_seen_at = payload.ts;
        device.lat = payload.lat;
        device.lng = payload.lng;
        device.safe = payload.safe;
      }
      if (state.selectedDevice === payload.id) {
        state.latest = { lat: payload.lat, lng: payload.lng, safe: payload.safe };
        updateMapPosition();
      }
    },
    order(payload) {
      if (payload.status === 'delivered') {
        toast(`订单 ${payload.order_no} 已送达${payload.distance_m != null ? `（${payload.distance_m} 米）` : ''}`);
      }
      scheduleRefresh();
    },
    event(payload) {
      if (payload.type === 'unsafe' || payload.type === 'sos') {
        showUnsafeAlert(payload);
      }
      scheduleRefresh();
    },
    command() {
      /* noop */
    },
  });
}

let refreshPending = null;
function scheduleRefresh() {
  if (refreshPending) return;
  refreshPending = setTimeout(() => {
    refreshPending = null;
    refreshAll(true);
  }, 600);
}

boot();
