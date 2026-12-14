#pragma once

// The end of the setup page, served directly from flash by config_send_html.
// Use the defaults in the markup so restored form values count as edits too.
static const char portal_review[] PROGMEM = R"HTML(
<button type="submit" id="review-open" hidden disabled>Save &amp; Reboot</button>
<noscript>
  <label><input type="checkbox" style="width:auto" required> I have reviewed my settings and want to reboot.</label>
  <button type="submit">Save &amp; Reboot</button>
</noscript>
</form>
<style>
#review:not([open]){display:none}
#review{box-sizing:border-box;width:min(540px,calc(100% - 24px));max-width:none;
  padding:0;background:#171b30;color:#f5f6ff;border:1px solid #525b77;border-radius:12px;
  box-shadow:0 12px 40px #0007;font-size:14px;line-height:1.4}
#review::backdrop{background:rgba(3,5,14,.68)}
#review>div{display:flex;flex-direction:column;max-height:85vh;max-height:85dvh;padding:16px;box-sizing:border-box}
#review h2{margin:0;padding:0;background:none;color:inherit;font-size:22px}
#review p{margin:4px 0 14px;color:#bcc3d6}
#review button{margin:0;padding:8px;min-height:44px;font-size:16px;font-weight:bold;border-radius:7px}
#review #review-close{position:absolute;top:5px;right:4px;width:44px;background:none;font-size:24px}
#review section{overflow:auto;overscroll-behavior:contain}
#review table{width:100%;table-layout:fixed;border-spacing:0;text-align:left;font-size:clamp(12px,3.55vw,15px)}
#review th,#review td{padding:9px 2px;border-bottom:1px solid #424960;overflow-wrap:anywhere}
#review thead th{position:sticky;top:0;background:#171b30}
#review th:first-child{width:40%}
#review tbody th{font-weight:500}
#review td{color:#c1c8da;white-space:pre-wrap}
#review :is(th,td):nth-child(3){width:7%;text-align:center}
#review td:last-child{font-weight:bold;color:#8ef0ac}
#review aside{display:flex;gap:8px;color:#ffca76;margin:14px 0}
#review footer{display:flex;gap:10px}
#review #review-cancel{width:55%;background:none;border:1px solid #9da7bc}
@media(min-width:560px) and (min-height:500px){
  #review>div{padding:22px}
  #review #review-close{top:12px;right:10px}
  #review th,#review td{padding:11px 4px}
  #review :is(th,td):nth-child(2){text-align:right}
  #review :is(th,td):nth-child(3){width:10%}
  #review aside{margin:18px 0}
}
@media(max-height:440px){#review>div{max-height:96vh;padding:8px 14px}#review aside,#review p{margin:4px 0}}
</style>
<dialog id="review" aria-labelledby="review-title" aria-describedby="review-count">
  <div>
    <h2 id="review-title">Review changes</h2>
    <button id="review-close" aria-label="Close">&times;</button>
    <p id="review-count"></p>
    <section>
      <table>
        <thead><tr><th>Setting</th><th>Before</th><th></th><th>After</th></tr></thead>
        <tbody></tbody>
      </table>
    </section>
    <aside><b aria-hidden="true">&#9432;</b> RGNode will reboot and disconnect you from setup.</aside>
    <footer>
      <button id="review-cancel" autofocus>Cancel</button>
      <button id="review-save">Save &amp; Reboot</button>
    </footer>
  </div>
</dialog>
<script>
(() => {
  const form = document.getElementById('setup');
  const fields = form.elements;
  const dialog = document.getElementById('review');
  const table = dialog.querySelector('table');
  const save = document.getElementById('review-save');
  const warning = dialog.querySelector('aside').textContent.trim();

  function labelFor(field) {
    const slot = /^bb(\d+)_(host|port)$/.exec(field.name);
    if (slot) return 'Backbone ' + (Number(slot[1]) + 1) + ' ' + slot[2];
    let label = field.previousElementSibling;
    while (label && label.tagName !== 'LABEL') label = label.previousElementSibling;
    return label ? label.textContent.trim() : field.name;
  }

  // Match the save handler's common conversions. Never change the submitted inputs.
  function display(field, value) {
    if (field.name === 'freq') {
      const n = value.trim().replace(',', '.');
      return Number(n) / (n.includes('.') ? 1 : 1e6) + ' MHz';
    }
    if (field.name === 'node_name' || /^bb\d+_host$/.test(field.name)) return value.trim();
    if (field.name === 'mdns_name') return value.toLowerCase().replace(/[^a-z0-9-]/g, '').replace(/^-+|-+$/g, '');
    if (/^(tlm_req|upd_addr|upd_key)/.test(field.name)) {
      const key = field.name.startsWith('upd_key');
      const hex = value.toLowerCase().replace(key ? /[ :]/g : /[ :<>]/g, '');
      return hex.length === (key ? 64 : 32) && /^[a-f0-9]+$/.test(hex) && !/^0+$/.test(hex) ? hex : '';
    }
    if (field.name === 'advert_lat' || field.name === 'advert_lon') {
      const n = Number(value.trim().replace(',', '.'));
      return value.trim() && Math.abs(n) <= (field.name === 'advert_lat' ? 90 : 180) ? String(n) : '';
    }
    if (field.type === 'number') {
      if (field.name === 'txp') return Number(value || field.defaultValue) + ' dBm';
      if (field.name.endsWith('_port')) return String(Number(value) || 4242);
      if (field.name.startsWith('pg_') && !value) return 'Default';
      return String(Number(value));
    }
    return value;
  }

  // Whether the node has an IFAC passphrase once this form is saved. The
  // remove box is on the page only when one is saved.
  function ifacPassphraseAfter() {
    const clear = fields.ifac_pass_clear;
    if (clear && clear.checked) return false;
    return Boolean(fields.ifac_pass.value || clear);
  }

  // The save handler refuses a passphrase of the owner's when none is typed
  // and none is saved, so the browser asks for it before the review opens.
  function requireSetupPassphrase() {
    const pass = fields.setup_pass;
    pass.required = fields.setup_mode.value === '2' && !pass.hasAttribute('data-saved');
  }
  if (fields.setup_mode && fields.setup_pass) {
    fields.setup_mode.addEventListener('change', requireSetupPassphrase);
    window.addEventListener('pageshow', requireSetupPassphrase);
    requireSetupPassphrase();
  }

  function changes() {
    const rows = [];
    for (const field of fields) {
      const name = field.name;
      if (!name || field.disabled || field.type === 'checkbox') continue;
      if (field.type === 'password') {
        // The remove box takes precedence. Setup only stores a fixed passphrase in mode 2.
        if (name === 'setup_pass' && fields.setup_mode.value !== '2') continue;
        const clear = fields[name + '_clear'];
        const remove = clear && clear.checked;
        if (!remove && !field.value) continue;
        const saved = clear || field.hasAttribute('data-saved');
        const label = {psk:'WiFi password',ifac_pass:'IFAC passphrase',setup_pass:'Setup passphrase'}[name];
        rows.push([label || 'Password', saved ? 'Saved' : 'Not set', remove ? 'Removed' : saved ? 'Replaced' : 'Set']);
        continue;
      }
      let before, after;
      if (field.tagName === 'SELECT') {
        // A saved value the list does not offer has no option of its own: the
        // browser sends the first one, so that row is shown as a change.
        const original = Array.from(field.options).find(o => o.defaultSelected);
        before = original ? original.text : 'Unknown';
        after = field.options[field.selectedIndex].text;
        if (/^bb\d+_en$/.test(name) && !fields[name.replace('_en', '_host')].value.trim()) {
          after = field.options[0].text;
        }
        // The save handler turns IFAC off when it has neither a name nor a passphrase.
        if (name === 'ifac_en' && field.value === '1' && !fields.ifac_name.value && !ifacPassphraseAfter()) {
          after = Array.from(field.options).find(o => o.value === '0').text;
        }
      } else {
        before = display(field, field.defaultValue);
        after = display(field, field.value);
      }
      if (before === after) continue;
      const label = name === 'txp' ? 'TX Power' : name === 'freq' ? 'Frequency' : labelFor(field);
      rows.push([label, before || 'Not set', after || 'Not set']);
    }
    return rows;
  }

  form.addEventListener('submit', event => {
    event.preventDefault();
    if (save.disabled || dialog.open) return;
    const rows = changes();
    const count = rows.length === 0 ? 'No settings have changed.' :
      rows.length + (rows.length === 1 ? ' setting' : ' settings') + ' will change.';
    if (!dialog.showModal) {
      const lines = rows.map(([label, a, b]) => label + ': ' + a + ' → ' + b);
      if (window.confirm([count, ...lines, warning].join('\n'))) commit();
      return;
    }
    document.getElementById('review-count').textContent = count;
    table.hidden = !rows.length;
    const body = table.tBodies[0];
    body.textContent = '';
    for (const [label, before, after] of rows) {
      const row = body.insertRow();
      const heading = document.createElement('th');
      heading.scope = 'row';
      heading.textContent = label;
      row.appendChild(heading);
      row.insertCell().textContent = before;
      row.insertCell().textContent = '→';
      row.insertCell().textContent = after;
    }
    dialog.showModal();
    table.parentElement.scrollTop = 0;
  });

  function commit() {
    if (save.disabled) return;
    if (!form.checkValidity()) {
      if (dialog.open) dialog.close();
      form.reportValidity();
      return;
    }
    save.disabled = true;
    form.submit();
  }
  save.onclick = commit;
  document.getElementById('review-close').onclick =
    document.getElementById('review-cancel').onclick = () => dialog.close();
  window.addEventListener('pageshow', () => { save.disabled = false; });
  const openButton = document.getElementById('review-open');
  openButton.disabled = false;
  openButton.hidden = false;
})();
</script>
</body></html>
)HTML";
