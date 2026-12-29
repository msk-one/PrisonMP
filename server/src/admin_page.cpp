#include "admin_web.h"

#include <string>

namespace prisonmp {

const char* AdminPageHtml() {
    static const std::string page = std::string(R"page(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>PrisonMP admin</title>
<style>
:root { color-scheme: dark; --bg: #121417; --panel: #1b1f24; --line: #2a3038; --text: #e6e8eb; --dim: #8b949e;
  --accent: #f2b632; --bad: #e5534b; --good: #57ab5a; }
* { box-sizing: border-box; }
body { margin: 0; background: var(--bg); color: var(--text); font: 14px/1.45 "Segoe UI", system-ui, sans-serif; }
header { display: flex; align-items: baseline; gap: 16px; padding: 14px 20px; border-bottom: 1px solid var(--line); }
header h1 { font-size: 18px; margin: 0; color: var(--accent); }
header .facts { color: var(--dim); }
main { display: grid; grid-template-columns: 1fr 1fr; gap: 16px; padding: 16px 20px; }
section { background: var(--panel); border: 1px solid var(--line); border-radius: 8px; padding: 12px 14px; min-width: 0; }
section.wide { grid-column: 1 / -1; }
h2 { font-size: 13px; text-transform: uppercase; letter-spacing: .06em; color: var(--dim); margin: 0 0 8px; }
table { width: 100%; border-collapse: collapse; }
td, th { text-align: left; padding: 6px 6px; border-top: 1px solid var(--line); vertical-align: top; }
th { color: var(--dim); font-weight: 600; border-top: 0; }
td.ids { font: 12px Consolas, monospace; color: var(--dim); word-break: break-all; white-space: pre-line; }
td.actions { white-space: nowrap; text-align: right; }
button { background: #2d333b; color: var(--text); border: 1px solid #444c56; border-radius: 6px; padding: 4px 10px;
  font: inherit; cursor: pointer; }
button:hover { border-color: var(--accent); }
button.bad { border-color: #6e2b28; }
button.bad:hover { background: #3d1f1d; border-color: var(--bad); }
button.on { border-color: var(--accent); color: var(--accent); }
header .speed { margin-left: auto; color: var(--dim); display: flex; gap: 6px; align-items: center; }
header .paused { color: #e0a030; }
.state-running { color: var(--good); }
.state-failed { color: var(--bad); }
.empty { color: var(--dim); padding: 6px 0; }
#log { height: 340px; overflow: auto; background: #0d1014; border: 1px solid var(--line); border-radius: 6px; padding: 8px;
  font: 12px/1.5 Consolas, monospace; white-space: pre-wrap; word-break: break-all; }
#log .error { color: var(--bad); }
#log .admin { color: var(--accent); }
form.row { display: flex; gap: 8px; margin-top: 8px; }
input { flex: 1; background: #0d1014; color: var(--text); border: 1px solid #444c56; border-radius: 6px; padding: 6px 10px; font: inherit; }
input:focus { outline: none; border-color: var(--accent); }
#login { max-width: 460px; margin: 12vh auto; }
#login p { color: var(--dim); }
.hint { color: var(--dim); font-size: 12px; margin-top: 6px; }
@media (max-width: 900px) { main { grid-template-columns: 1fr; } }
</style>
</head>
<body>
<section id="login" hidden>
  <h2>PrisonMP admin</h2>
  <p>Paste the token from the server's admin.token file, or open the panel with admin-panel.bat.</p>
  <form class="row" id="loginForm"><input id="tokenInput" type="password" autocomplete="off" placeholder="Token"><button>Open</button></form>
  <div class="hint" id="loginError"></div>
</section>
<div id="app" hidden>
<header><h1 id="serverName">PrisonMP</h1><span class="facts" id="facts"></span><span class="speed" id="speed"></span></header>
<main>
  <section><h2>Players</h2><div id="players"></div></section>
  <section><h2>Resources</h2><div id="resources"></div>
    <div class="hint">Restart runs the code loaded at server startup. Restart the server to pick up edits.</div>
  </section>
  <section class="wide"><h2>Server</h2>
    <div class="row"><button id="saveNow">Save the prison now</button> <button id="restartServer">Restart the server</button> <button id="stopServer" class="bad">Stop the server</button></div>
    <div class="hint">Both save the prison first. Restart needs the server to be started by start-server.bat, start-server.sh or a service: they start it again. Started any other way, it only stops.</div>
  </section>
  <section class="wide"><h2>Server log</h2><div id="log"></div>
    <form class="row" id="commandForm"><input id="commandInput" autocomplete="off" placeholder="Console command, such as players, say hello, restart quiet_shift, add_ace ..."><button>Run</button></form>
    <div class="hint">Anything the server console takes. Commands run as the console.</div>
  </section>
  <section class="wide"><h2>Bans</h2><div id="bans"></div></section>
</main>
</div>
<script>
(function () {
  var token = '';
  var logNext = 0;
  var stateTimer = null;
  var logTimer = null;
  var hash = location.hash.match(/token=([0-9a-f]+)/);
  if (hash) { sessionStorage.setItem('prisonmpToken', hash[1]); history.replaceState(null, '', location.pathname); }
  token = sessionStorage.getItem('prisonmpToken') || '';

  function el(tag, attrs, children) {
    var node = document.createElement(tag);
    Object.keys(attrs || {}).forEach(function (key) {
      if (key === 'text') { node.textContent = attrs[key]; }
      else if (key === 'onclick') { node.addEventListener('click', attrs[key]); }
      else { node.setAttribute(key, attrs[key]); }
    });
    (children || []).forEach(function (child) { node.appendChild(child); });
    return node;
  }

  function api(path, body) {
    var options = { headers: { 'Authorization': 'Bearer ' + token } };
    if (body) { options.method = 'POST'; options.headers['Content-Type'] = 'application/json'; options.body = JSON.stringify(body); }
    return fetch(path, options).then(function (response) {
      if (response.status === 401) { logout('That token was not accepted.'); throw new Error('unauthorized'); }
      return response.json();
    });
  }

  function run(line) { return api('/api/command', { line: line }).then(refresh); }

  function table(headers, rows) {
    if (!rows.length) { return el('div', { 'class': 'empty', text: 'None' }); }
    var head = el('tr', {}, headers.map(function (h) { return el('th', { text: h }); }));
    return el('table', {}, [head].concat(rows));
  }

  function reasonThen(verb, target) {
    var reason = prompt(verb + ' ' + target.name + ': reason (optional)', '');
    if (reason === null) { return; }
    run(verb + ' ' + target.actor + (reason.trim() ? ' ' + reason.trim() : ''));
  }

  function render(state) {
    var server = state.server;
    document.getElementById('serverName').textContent = server.name;
    var minutes = Math.floor(server.uptimeSeconds / 60);
    document.getElementById('facts').textContent = state.players.length + ' / ' + server.maxPlayers + ' players, port ' +
      server.port + ', up ' + Math.floor(minutes / 60) + 'h ' + (minutes % 60) + 'm, world ' + server.world +
      ', checkpoints ' + server.checkpoints + ', PrisonMP ' + server.version + ' (protocol ' + server.protocol + ')';
    var speedButton = function (s) {
      return el('button', { 'class': server.speed === s ? 'on' : '', text: s === 0 ? 'Pause' : s + 'x', onclick: function () { run('speed ' + s); } });
    };
    document.getElementById('speed').replaceChildren(
      el('span', { 'class': 'paused', text: server.paused ? server.paused + ' ' : '' }),
      document.createTextNode('Game speed '), ...server.speeds.map(speedButton));
    var players = state.players.map(function (p) {
      return el('tr', {}, [
        el('td', { text: String(p.actor) }),
        el('td', { text: p.name + (p.ready ? '' : ' (joining)') }),
        el('td', { text: p.role }),
        el('td', { 'class': 'ids', text: p.identifiers.concat(p.address ? ['address ' + p.address] : []).join('\n') || 'none' }),
        el('td', { 'class': 'actions' }, [
          el('button', { text: 'Kick', onclick: function () { reasonThen('kick', p); } }), document.createTextNode(' '),
          el('button', { 'class': 'bad', text: 'Ban', onclick: function () { reasonThen('ban', p); } })
        ])
      ]);
    });
    document.getElementById('players').replaceChildren(table(['#', 'Name', 'Role', 'Identifiers', ''], players));
    var resources = state.resources.map(function (r) {
      var buttons = r.state === 'running'
        ? [el('button', { text: 'Restart', onclick: function () { run('restart ' + r.name); } }), document.createTextNode(' '),
           el('button', { 'class': 'bad', text: 'Stop', onclick: function () { run('stop ' + r.name); } })]
        : [el('button', { text: 'Start', onclick: function () { run('start ' + r.name); } })];
      return el('tr', {}, [el('td', { text: r.name }), el('td', { 'class': 'state-' + r.state, text: r.state }), el('td', {}, buttons)]);
    });
    document.getElementById('resources').replaceChildren(table(['Resource', 'State', ''], resources));
    var bans = state.bans.map(function (b) {
      return el('tr', {}, [
        el('td', { 'class': 'ids', text: b.identifier }),
        el('td', { text: b.reason }),
        el('td', { text: new Date(b.since * 1000).toLocaleString() }),
        el('td', {}, [el('button', { text: 'Unban', onclick: function () { run('unban ' + b.identifier); } })])
      ]);
    });
    document.getElementById('bans').replaceChildren(table(['Identifier', 'Reason', 'Since', ''], bans));
  }

  function refresh() { return api('/api/state').then(render).catch(function () {}); }

  function pullLog() {
    return api('/api/log?after=' + logNext).then(function (data) {
      var box = document.getElementById('log');
      var a)page") +
        std::string(R"page(tBottom = box.scrollTop + box.clientHeight >= box.scrollHeight - 8;
      data.lines.forEach(function (entry) {
        var text = entry[1];
        var cls = /^(ts=\S+ )?error=|console-error|failed/.test(text) ? 'error' : (/admin-web-command|player-removed|banned|unbanned|ace-changed/.test(text) ? 'admin' : '');
        box.appendChild(el('div', cls ? { 'class': cls, text: text } : { text: text }));
      });
      while (box.childNodes.length > 2000) { box.removeChild(box.firstChild); }
      logNext = data.next;
      if (atBottom) { box.scrollTop = box.scrollHeight; }
    }).catch(function () {});
  }

  function start() {
    document.getElementById('login').hidden = true;
    document.getElementById('app').hidden = false;
    refresh().then(pullLog);
    stateTimer = setInterval(refresh, 2000);
    logTimer = setInterval(pullLog, 1000);
  }

  function logout(message) {
    clearInterval(stateTimer); clearInterval(logTimer);
    sessionStorage.removeItem('prisonmpToken');
    token = '';
    document.getElementById('app').hidden = true;
    document.getElementById('login').hidden = false;
    document.getElementById('loginError').textContent = message || '';
  }

  document.getElementById('loginForm').addEventListener('submit', function (event) {
    event.preventDefault();
    token = document.getElementById('tokenInput').value.trim();
    sessionStorage.setItem('prisonmpToken', token);
    start();
  });
  document.getElementById('saveNow').addEventListener('click', function () { run('checkpoint').then(pullLog); });
  document.getElementById('restartServer').addEventListener('click', function () {
    if (window.confirm('Restart the server? Everyone playing is disconnected for a moment and can rejoin. The prison is saved first.')) { run('restart'); }
  });
  document.getElementById('stopServer').addEventListener('click', function () {
    if (window.confirm('Stop the server? Everyone playing is disconnected. The prison is saved first.')) { run('quit'); }
  });
  document.getElementById('commandForm').addEventListener('submit', function (event) {
    event.preventDefault();
    var input = document.getElementById('commandInput');
    var line = input.value.trim();
    if (!line) { return; }
    input.value = '';
    run(line).then(pullLog);
  });
  if (token) { start(); } else { logout(''); }
})();
</script>
</body>
</html>
)page");
    return page.c_str();
}

} // namespace prisonmp
