'use strict';

const byId = (id) => document.getElementById(id);
const canvas = byId('map');
const tileLayer = byId('map-tiles');
const tileSize = 256;
const mercatorLimit = 85.05112878;
const earthCircumference = 2 * Math.PI * 6378137;
let tileViewport = '';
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

function mercator(lon, lat, aroundLon) {
  const offset = ((lon - aroundLon + 540) % 360) - 180;
  const radians = Math.max(-mercatorLimit, Math.min(mercatorLimit, lat)) * Math.PI / 180;
  return [(aroundLon + offset + 180) / 360, (1 - Math.asinh(Math.tan(radians)) / Math.PI) / 2];
}

function geographicView(bounds, width, height) {
  if (!bounds || bounds[1] <= -mercatorLimit || bounds[3] >= mercatorLimit) return null;
  const [west, south, east, north] = bounds;
  const midLon = (west + east) / 2;
  const midLat = (south + north) / 2;
  const [minX, minY] = mercator(west, north, midLon);
  const [maxX, maxY] = mercator(east, south, midLon);
  const groundPerWorld = (lat) => earthCircumference * Math.cos(lat * Math.PI / 180);
  const margin = 1150 / groundPerWorld(midLat);
  const pixelsPerWorld = Math.min(width / (maxX - minX + 2 * margin),
                                  height / (maxY - minY + 2 * margin));
  const left = (minX + maxX) * pixelsPerWorld / 2 - width / 2;
  const top = (minY + maxY) * pixelsPerWorld / 2 - height / 2;
  return {
    left, top, pixelsPerWorld,
    point({lon, lat}) {
      const [x, y] = mercator(lon, lat, midLon);
      return [x * pixelsPerWorld - left, y * pixelsPerWorld - top];
    },
    scale(lat = midLat) { return pixelsPerWorld / groundPerWorld(lat); }
  };
}

function updateTiles(view, width, height) {
  const key = view ? [view.left, view.top, view.pixelsPerWorld, width, height].join(':') : '';
  if (key === tileViewport) return;
  tileViewport = key;
  const status = byId('map-background-status');
  status.hidden = true;
  if (!view) {
    tileLayer.replaceChildren();
    return;
  }
  const zoom = Math.max(0, Math.min(19, Math.round(Math.log2(view.pixelsPerWorld / tileSize))));
  const tilesPerAxis = 2 ** zoom;
  const size = view.pixelsPerWorld / tilesPerAxis;
  const firstX = Math.floor(view.left / size);
  const lastX = Math.ceil((view.left + width) / size);
  const firstY = Math.max(0, Math.floor(view.top / size));
  const lastY = Math.min(tilesPerAxis, Math.ceil((view.top + height) / size));
  const images = [];
  for (let y = firstY; y < lastY; y++) {
    for (let x = firstX; x < lastX; x++) {
      const image = new Image();
      const left = Math.round(x * size - view.left);
      const top = Math.round(y * size - view.top);
      image.alt = '';
      image.style.left = left + 'px';
      image.style.top = top + 'px';
      image.style.width = Math.round((x + 1) * size - view.left) - left + 'px';
      image.style.height = Math.round((y + 1) * size - view.top) - top + 'px';
      image.addEventListener('error', () => {
        if (tileViewport !== key || !image.isConnected) return;
        image.hidden = true;
        status.hidden = false;
      }, {once: true});
      const wrappedX = ((x % tilesPerAxis) + tilesPerAxis) % tilesPerAxis;
      image.src = `https://tile.openstreetmap.org/${zoom}/${wrappedX}/${y}.png`;
      images.push(image);
    }
  }
  tileLayer.replaceChildren(...images);
}

function localView(road, frame, width, height) {
  const points = [[0, 0], ...road];
  if (frame?.offender) points.push([frame.offender.east, frame.offender.north]);
  if (frame?.victim) points.push([frame.victim.east, frame.victim.north]);
  const [west, south, east, north] = points.reduce(([west, south, east, north], [x, y]) =>
    [Math.min(west, x), Math.min(south, y), Math.max(east, x), Math.max(north, y)], [0, 0, 0, 0]);
  const scale = Math.min(width / (east - west + 2300), height / (north - south + 2300));
  return {
    point({east: x, north: y}) {
      return [width / 2 + (x - (west + east) / 2) * scale,
              height / 2 - (y - (south + north) / 2) * scale];
    },
    scale() { return scale; }
  };
}

function drawMap() {
  const width = canvas.clientWidth;
  const height = canvas.clientHeight;
  if (!width || !height) return;
  const ratio = window.devicePixelRatio || 1;
  const pixelWidth = Math.round(width * ratio);
  const pixelHeight = Math.round(height * ratio);
  if (canvas.width !== pixelWidth) canvas.width = pixelWidth;
  if (canvas.height !== pixelHeight) canvas.height = pixelHeight;
  const ctx = canvas.getContext('2d');
  ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
  ctx.clearRect(0, 0, width, height);
  const frame = connectionError ? null : state?.frame;
  const geographic = geographicView(state?.scenario?.map_bounds, width, height);
  const road = (geographic ? state?.scenario?.map_route : state?.scenario?.road) || [];
  const view = geographic || localView(road, frame, width, height);
  // Only fixed scenario bounds determine which tiles leave the browser.
  updateTiles(geographic, width, height);

  if (road.length > 1) {
    ctx.lineCap = 'round';
    ctx.lineJoin = 'round';
    ctx.beginPath();
    road.forEach(([x, y], index) => {
      const point = view.point(geographic ? {lon: x, lat: y} : {east: x, north: y});
      if (index === 0) ctx.moveTo(...point);
      else ctx.lineTo(...point);
    });
    ctx.strokeStyle = '#fff';
    ctx.lineWidth = 7;
    ctx.stroke();
    ctx.strokeStyle = '#306399';
    ctx.lineWidth = 3;
    ctx.stroke();
  }

  if (frame?.offender) {
    const offender = view.point(frame.offender);
    const victim = frame.victim && view.point(frame.victim);
    const scale = view.scale(frame.offender.lat);
    ctx.setLineDash([5, 5]);
    ctx.lineWidth = 2;
    for (const [radius, stroke, fill] of [[1000, '#315f92', '#2b7ccc19'], [100, '#a82336', '#ff604e38']]) {
      ctx.beginPath();
      ctx.arc(...offender, radius * scale, 0, 2 * Math.PI);
      ctx.fillStyle = fill;
      ctx.fill();
      ctx.strokeStyle = stroke;
      ctx.stroke();
    }
    ctx.setLineDash([]);
    if (victim) {
      ctx.strokeStyle = frame.urgent ? '#a82336' : '#315f92';
      ctx.beginPath();
      ctx.moveTo(...offender);
      ctx.lineTo(...victim);
      ctx.stroke();
    }
    const point = (item, color, radius) => {
      ctx.fillStyle = color;
      ctx.strokeStyle = '#fff';
      ctx.lineWidth = 2;
      ctx.beginPath();
      ctx.arc(...item, radius, 0, 2 * Math.PI);
      ctx.fill();
      ctx.stroke();
    };
    if (victim) point(victim, '#18836f', 10);
    point(offender, '#e17a24', 6.5);
  }

  const scale = view.scale();
  const scaleDistance = scale > .21 ? 250 : 500;
  const scaleWidth = scaleDistance * scale;
  ctx.fillStyle = '#fffffff2';
  ctx.fillRect(12, height - 43, Math.max(scaleWidth, 42) + 14, 30);
  ctx.fillStyle = '#3c5a71';
  ctx.font = '12px sans-serif';
  ctx.fillText(scaleDistance + ' m', 19, height - 26);
  ctx.fillRect(19, height - 19, scaleWidth, 2);
  ctx.fillRect(19, height - 23, 2, 6);
  ctx.fillRect(19 + scaleWidth, height - 23, 2, 6);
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
