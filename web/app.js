'use strict';

const byId = (id) => document.getElementById(id);
const canvas = byId('map');
let state = null;
let busy = false;
let generation = 0;
let connectionError = '';
let controlError = '';
let displayedFrame = '';
let displayedMs;

const phases = {
  ready: '재생 대기', playing: '재생 중', paused: '일시정지',
  ended: '재생 완료', error: '평가 실패'
};
const stages = {
  ready: ['재생 대기', '시나리오를 선택해 재생하세요.'],
  normal: ['평상시 감시', '1km 밖입니다. 현재 피해자 위치는 비공개입니다.'],
  response: ['1km 대응', '현재 프레임의 피해자 위치를 수신했습니다.'],
  urgent: ['긴급', '서버가 공개된 두 위치로 100m 이내임을 확인했습니다.'],
  error: ['평가 실패', '처리 오류가 발생했습니다. 처음부터 다시 재생할 수 있습니다.']
};

const time = (ms) => ms == null ? '—' : (ms / 1000).toFixed(ms % 1000 === 0 ? 0 : 3) + '초';
const elapsed = (ms) => ms == null ? '—' : ms < 1000 ? Math.round(ms) + ' ms' : (ms / 1000).toFixed(2) + ' s';
const coords = (point) => point.lat.toFixed(6) + '°, ' + point.lon.toFixed(6) + '°';

async function jsonRequest(path, options) {
  const response = await fetch(path, options);
  const data = await response.json();
  if (!response.ok) throw new Error(data.error || '요청을 처리하지 못했습니다.');
  return data;
}

function appendEvents(events) {
  const list = byId('events');
  byId('empty-events').hidden = events.length !== 0;
  const items = [...events].reverse().map((event) => {
    const row = document.createElement('li');
    const label = document.createElement('time');
    label.textContent = time(event.t_ms);
    const message = document.createElement('span');
    const details = [];
    if (event.entry) details.push('1km 진입 · 경찰 → 피해자 · 보호관찰관 → 가해자');
    if (event.urgent) details.push('100m 긴급');
    if (event.exit) details.push('1km 이탈 · 피해자 위치 비공개');
    message.textContent = details.join(' / ');
    row.append(label, message);
    return row;
  });
  list.replaceChildren(...items);
}

function drawMap() {
  const width = canvas.clientWidth;
  const height = canvas.clientHeight;
  if (!width || !height) return;
  const ratio = window.devicePixelRatio || 1;
  canvas.width = Math.round(width * ratio);
  canvas.height = Math.round(height * ratio);
  const ctx = canvas.getContext('2d');
  ctx.scale(ratio, ratio);
  const frame = connectionError ? null : state?.frame;
  const road = state?.scenario?.road || [];
  const points = [...road];
  if (frame?.offender) points.push([frame.offender.east, frame.offender.north]);
  if (frame?.victim) points.push([frame.victim.east, frame.victim.north]);
  if (!points.length) points.push([0, 0]);

  const xs = points.map(([east]) => east);
  const ys = points.map(([, north]) => north);
  const centerX = (Math.max(...xs) + Math.min(...xs)) / 2;
  const centerY = (Math.max(...ys) + Math.min(...ys)) / 2;
  const scale = Math.min(width / Math.max(2350, Math.max(...xs) - Math.min(...xs) + 660),
                         height / Math.max(2350, Math.max(...ys) - Math.min(...ys) + 660));
  const x = (east) => width / 2 + (east - centerX) * scale;
  const y = (north) => height / 2 - (north - centerY) * scale;
  const grid = scale < .14 ? 500 : 250;

  ctx.fillStyle = '#eaf2f8';
  ctx.fillRect(0, 0, width, height);
  ctx.strokeStyle = '#d9e7f0';
  ctx.lineWidth = 1;
  ctx.beginPath();
  for (let east = Math.floor((centerX - width / 2 / scale) / grid) * grid; x(east) < width; east += grid) {
    ctx.moveTo(x(east), 0);
    ctx.lineTo(x(east), height);
  }
  for (let north = Math.floor((centerY - height / 2 / scale) / grid) * grid; y(north) > 0; north += grid) {
    ctx.moveTo(0, y(north));
    ctx.lineTo(width, y(north));
  }
  ctx.stroke();
  if (road.length > 1) {
    ctx.setLineDash([]);
    ctx.lineCap = 'round';
    ctx.lineJoin = 'round';
    ctx.beginPath();
    road.forEach(([east, north], index) => {
      if (index === 0) ctx.moveTo(x(east), y(north));
      else ctx.lineTo(x(east), y(north));
    });
    ctx.strokeStyle = '#fff';
    ctx.lineWidth = 9;
    ctx.stroke();
    ctx.strokeStyle = '#8daec9';
    ctx.lineWidth = 3;
    ctx.stroke();
  }

  if (frame?.offender) {
    const a = frame.offender;
    ctx.setLineDash([5, 5]);
    ctx.lineWidth = 1.25;
    for (const [radius, stroke, fill] of [[1000, '#6294be', '#2b7ccc0a'], [100, '#b85f55', '#ff604e18']]) {
      ctx.beginPath();
      ctx.arc(x(a.east), y(a.north), radius * scale, 0, 2 * Math.PI);
      ctx.fillStyle = fill;
      ctx.fill();
      ctx.strokeStyle = stroke;
      ctx.stroke();
    }
    ctx.setLineDash([]);
    if (frame.victim) {
      ctx.strokeStyle = frame.urgent ? '#a82336' : '#7894a9';
      ctx.beginPath();
      ctx.moveTo(x(a.east), y(a.north));
      ctx.lineTo(x(frame.victim.east), y(frame.victim.north));
      ctx.stroke();
    }
    const point = (item, color, radius) => {
      ctx.fillStyle = color;
      ctx.strokeStyle = '#fff';
      ctx.lineWidth = 2;
      ctx.beginPath();
      ctx.arc(x(item.east), y(item.north), radius, 0, 2 * Math.PI);
      ctx.fill();
      ctx.stroke();
    };
    if (frame.victim) point(frame.victim, '#18836f', 10);
    point(a, '#e17a24', 6.5);
  }

  const scaleDistance = scale > .21 ? 250 : 500;
  ctx.fillStyle = '#3c5a71';
  ctx.font = '12px Geist, sans-serif';
  ctx.fillText(scaleDistance + ' m', 19, height - 26);
  ctx.fillRect(19, height - 19, scaleDistance * scale, 2);
  ctx.fillRect(19, height - 23, 2, 6);
  ctx.fillRect(19 + scaleDistance * scale, height - 23, 2, 6);
}

function render() {
  const frame = connectionError ? null : state?.frame;
  const phase = state?.phase || 'ready';
  const error = connectionError || state?.error || '';
  const stage = error ? 'error' : frame?.stage || 'ready';
  const [name, detail] = stages[stage];
  byId('error').hidden = !(controlError || error);
  byId('error').textContent = controlError || error;
  byId('status').dataset.stage = stage;
  if (byId('stage').textContent !== name) byId('stage').textContent = name;
  byId('stage-detail').textContent = detail;
  byId('directions').hidden = !frame?.entry;
  byId('frame-time').textContent = time(frame?.t_ms);
  byId('distance').textContent = frame?.victim ? frame.distance_m.toFixed(1) + ' m' : '—';
  byId('offender').textContent = frame ? coords(frame.offender) : '—';
  byId('victim').textContent = frame?.victim ? coords(frame.victim) : frame ? '비공개' : '공개 대기';
  byId('fhe-time').textContent = elapsed(frame?.evaluation_ms);
  byId('process-time').textContent = elapsed(frame?.total_ms);
  byId('scenario-description').textContent = state?.scenario?.description || '';
  byId('source').textContent = state?.scenario?.source || '';
  byId('map-wait').hidden = Boolean(frame);
  byId('map-wait').textContent = error ? '완료된 위치가 없습니다.' : '시나리오를 재생하면 위치가 표시됩니다.';
  byId('playback-phase').textContent = !state ? '연결 중' : state.pending_t_ms == null ?
    phases[phase] : phases[phase] + ' · ' + time(state.pending_t_ms) + ' 평가 중';
  byId('progress').max = state?.frame_count || 1;
  byId('progress').value = state?.completed || 0;
  byId('progress-text').textContent = (state?.completed || 0) + ' / ' + (state?.frame_count || 0);
  byId('scenario').disabled = busy || !state;
  if (state) byId('scenario').value = state.scenario.id;
  byId('play').disabled = busy || !state || !['ready', 'paused'].includes(phase);
  byId('pause').disabled = busy || phase !== 'playing';
  byId('restart').disabled = busy || !state;
  appendEvents(state?.events || []);
  drawMap();
  if (frame) {
    const key = state.run + ':' + frame.t_ms;
    if (key !== displayedFrame) {
      displayedFrame = key;
      displayedMs = Math.max(0, Date.now() - frame.started_at_ms);
    }
  }
  byId('display-time').textContent = elapsed(frame ? displayedMs : null);
}

async function control(action, scenario) {
  const request = ++generation;
  busy = true;
  controlError = '';
  render();
  try {
    const returned = await jsonRequest('/api/control', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({action, scenario})
    });
    if (request === generation) state = returned;
  } catch (error) {
    controlError = error.message;
  } finally {
    busy = false;
    render();
  }
}

async function poll() {
  const request = generation;
  try {
    const updated = await jsonRequest('/api/state');
    if (request === generation && !busy) {
      state = updated;
      connectionError = '';
      render();
    }
  } catch {
    connectionError = '관제 서버에 연결할 수 없습니다.';
    render();
  } finally {
    window.setTimeout(poll, 230);
  }
}

byId('scenario').addEventListener('change', (event) => control('select', event.target.value));
for (const action of ['play', 'pause', 'restart']) byId(action).addEventListener('click', () => control(action));
new ResizeObserver(drawMap).observe(canvas);
jsonRequest('/api/scenarios').then((catalog) => {
  for (const scenario of catalog) {
    byId('scenario').add(new Option(scenario.title, scenario.id));
  }
  poll();
}).catch((error) => {
  connectionError = error.message;
  render();
});
