#pragma once

// Loaded from the node, including when its setup WiFi has no internet.
static const char portal_client_js[] PROGMEM = R"JS(
window.portal = {
  key(hex) {
    if (!/^[0-9a-f]{64}$/.test(hex)) throw new Error('Reopen the setup portal and try again.');
    return Uint8Array.from(hex.match(/../g), b => parseInt(b, 16));
  },
  seal(action, text, key, sender = nacl.box.keyPair()) {
    const bytes = new TextEncoder().encode(text), message = new Uint8Array(1 + bytes.length);
    message[0] = action; message.set(bytes, 1);
    const nonce = nacl.randomBytes(nacl.box.nonceLength);
    const cipher = nacl.box(message, nonce, key, sender.secretKey);
    return [...sender.publicKey, ...nonce, ...cipher].map(b => b.toString(16).padStart(2, '0')).join('');
  },
  async post(path, fields, signal) {
    const r = await fetch(path, {method:'POST', body:new URLSearchParams(fields), cache:'no-store', signal});
    if (!r.ok) {
      const error = new Error(await r.text() || 'The node did not accept the request.');
      error.status = r.status;
      error.retryAfter = Number(r.headers.get('Retry-After'));
      throw error;
    }
    return r;
  },
  show(html) {
    document.open();
    document.write(html);
    document.close();
  },
  async login(form) {
    const error = form.querySelector('[role=alert]'), field = form.querySelector('input[type=password]');
    const button = form.querySelector('button');
    if (button.disabled) return;
    button.disabled = true; button.textContent = 'Signing in…'; error.textContent = '';
    try {
      const sender = nacl.box.keyPair(), key = this.key(form.dataset.key);
      const packet = this.seal(2, field.value, key, sender);
      const response = await this.post('/login', {packet});
      const bytes = new Uint8Array(await response.arrayBuffer()), n = nacl.box.nonceLength;
      const html = nacl.box.open(bytes.subarray(n), bytes.subarray(0,n), key, sender.secretKey);
      if (!html) throw new Error('Reopen the setup portal and try again.');
      field.value = '';
      this.show(new TextDecoder().decode(html));
    } catch (e) {
      error.textContent = e.message || 'Unable to sign in.';
      field.focus(); field.select();
      let left = e.retryAfter;
      const until = performance.now() + left * 1000;
      while (left > 0 && button.isConnected) {
        button.textContent = 'Try again in ' + left + 's';
        await new Promise(resolve => setTimeout(resolve, 1000));
        left = Math.ceil((until - performance.now()) / 1000);
      }
    } finally { button.disabled = false; button.textContent = 'Sign in'; }
  }
};
)JS";

inline void send_admin_login(portal_admin::Server& server, const portal_admin::Session& session) {
    String html = F(R"HTML(<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Admin sign-in · RGNode</title>
<style>
*{box-sizing:border-box}body{margin:0;padding:24px 16px;background:#1a1a2e;color:#e0e0e0;font:16px/1.45 system-ui,sans-serif}
main{max-width:380px;margin:6vh auto}header{font-weight:750;color:#ef536d;font-size:1.45rem;margin-bottom:16px}
section{padding:24px;border:1px solid #31415b;border-radius:8px;background:#101a2d}
h1{font-size:1.4rem;margin:0 0 4px}p{color:#b4bdce;font-size:.88rem;margin:0 0 18px}
label{display:block;color:#cad2df;font-size:.9rem;margin:0 0 5px}
input,button{width:100%;font:inherit;border-radius:5px;padding:10px 12px}
input{background:#16213e;color:#fff;border:1px solid #51637c}input:focus{outline:2px solid #f2788c;outline-offset:1px}
button{color:white;background:#ad2944;border:0;font-weight:650;cursor:pointer;margin-top:16px}
button:disabled{opacity:.65}[role=alert]{color:#ffabb9;margin:6px 0 0}[role=alert]:empty{display:none}
</style><script src="/admin-box.js" defer></script><script src="/portal-client.js" defer></script></head>
<body><main><header>RGNode</header><section><h1>Admin sign-in</h1><p>)HTML");
    if (session.settings.mode == portal_admin::Mode::Random)
        html += F("Enter the code shown on the node display. Without a display, type ? in the wired serial console.");
    else html += F("Use the password you chose in Setup access.");
    html += F(R"HTML(</p>
<form onsubmit="event.preventDefault();portal.login(this)" data-key=")HTML");
    html += session.public_hex;
    html += F(R"HTML("><label for="admin-password">Admin password</label>
<input id="admin-password" type="password" )HTML");
    if (session.settings.mode == portal_admin::Mode::Random) {
        html += F("autocomplete='one-time-code' maxlength='");
        html += String(session.settings.random_length);
        html += F("'");
    }
    else html += F("autocomplete='current-password' maxlength='64'");
    html += F(R"HTML( required>
<p role="alert" aria-live="polite"></p><button type="submit">Sign in</button>
<noscript><p>Enable JavaScript to sign in.</p></noscript></form></section></main></body></html>)HTML");
    server.send(200, "text/html; charset=utf-8", html);
}
