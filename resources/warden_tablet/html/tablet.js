// The tablet page. Lua talks to it with sendNuiMessage (a 'message' event
// here) and it answers with fetch() to https://<resource>/<callback>.

const resource = GetParentResourceName();
const tablet = document.getElementById('tablet');
const log = document.getElementById('log');
const text = document.getElementById('text');
const status = document.getElementById('status');

function post(name, data) {
  return fetch('https://' + resource + '/' + name, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json; charset=UTF-8' },
    body: JSON.stringify(data || {}),
  }).then((response) => response.json());
}

window.addEventListener('message', (event) => {
  const data = event.data;
  if (data.type === 'show') {
    tablet.classList.toggle('hidden', !data.show);
    status.textContent = '';
    if (data.show) text.focus();
  } else if (data.type === 'state') {
    document.getElementById('where').textContent = data.camera
      ? 'Warden ' + data.actor + ', camera at ' + data.camera.x + ', ' + data.camera.y
      : 'Warden ' + data.actor;
  } else if (data.type === 'radio') {
    const empty = log.querySelector('.empty');
    if (empty) empty.remove();
    const item = document.createElement('li');
    const who = document.createElement('b');
    who.textContent = data.from + ': ';
    item.append(who, document.createTextNode(data.text));
    log.append(item);
    log.scrollTop = log.scrollHeight;
  }
});

document.getElementById('send').addEventListener('submit', (event) => {
  event.preventDefault();
  post('radio', { text: text.value }).then((answer) => {
    status.textContent = answer.ok ? '' : answer.error;
    if (answer.ok) text.value = '';
  });
});

document.getElementById('close').addEventListener('click', () => post('close'));
window.addEventListener('focus', () => {
  if (!tablet.classList.contains('hidden') && document.activeElement !== text) text.focus();
});
window.addEventListener('keydown', (event) => {
  if (event.key === 'Escape') post('close');
});
