#pragma once

// The password inputs deliberately have no name: the browser can only submit
// the encrypted value. The node serves TweetNaCl locally, including offline.
inline void append_admin_form(String& html, const portal_admin::Session& session) {
    using portal_admin::Mode;
    html += F("<h2>Setup access</h2><label for='portal_login'>Admin login</label>"
              "<select id='portal_login' name='portal_login'><option value='0'");
    if (session.settings.mode == Mode::Off) html += F(" selected");
    html += F(">Off</option><option value='2'");
    if (session.settings.mode == Mode::Fixed) html += F(" selected");
    html += F(">Fixed password</option><option value='1'");
    if (session.settings.mode == Mode::Random) html += F(" selected");
    html += F(">Random password each setup</option></select>"
              "<div id='fixed-fields' hidden><label for='admin-pw'>New admin password</label>"
              "<input type='password' id='admin-pw' autocomplete='new-password' minlength='6' maxlength='64'>"
              "<label for='admin-confirm'>Confirm password</label>"
              "<input type='password' id='admin-confirm' autocomplete='new-password' maxlength='64'>"
              "<p class='note'>Use 6 to 64 printable ASCII characters.</p>");
    if (session.settings.mode == Mode::Fixed) html += F("<p class='note'>Leave both fields empty to keep your password.</p>");
    html += F("</div><div id='random-fields' hidden><label for='portal_length'>Random password length</label>"
              "<select id='portal_length' name='portal_length'>");
    for (uint8_t length = portal_admin::DEFAULT_RANDOM; length <= portal_admin::MAX_RANDOM; ++length) {
        const bool selected = length == session.settings.random_length;
        if (length > session.max_random_length && !selected) continue;
        html += F("<option value='"); html += String(length);
        html += selected ? F("' selected>") : F("'>");
        html += String(length); html += F(" characters</option>");
    }
    html += F("</select><p class='note'>A new password is generated each time setup starts. "
              "Read it on the display or type ? in the wired serial console at 115200 baud.</p></div>"
              "<p class='note' id='off-note'>Anyone connected to RGNode-Setup can edit settings.</p>"
              "<p id='admin-save-status' role='alert' aria-live='polite'></p><input type='hidden' id='portal-box' name='portal_box' data-key='");
    html += session.public_hex;
    html += F("' data-fixed='");
    html += session.settings.mode == Mode::Fixed ? '1' : '0';
    html += F("'><script src='/admin-box.js' defer></script><script src='/portal-client.js' defer></script>");
    html += F(R"JS(<script>
(() => {
  const byId = id => document.getElementById(id);
  const mode = byId('portal_login'), pw = byId('admin-pw'), confirm = byId('admin-confirm');
  const box = byId('portal-box');
  function showMode() {
    const fixed = mode.value === '2';
    byId('fixed-fields').hidden = !fixed;
    byId('random-fields').hidden = byId('portal_length').disabled = mode.value !== '1';
    byId('off-note').hidden = mode.value !== '0';
    pw.disabled = confirm.disabled = !fixed;
    pw.required = confirm.required = fixed && box.dataset.fixed !== '1';
    if (!fixed) pw.value = confirm.value = '';
    box.value = '';
    confirm.setCustomValidity('');
    pw.setCustomValidity('');
  }
  mode.addEventListener('change', showMode);
  showMode();
  for (const field of [pw, confirm]) field.addEventListener('input', () => {
    pw.setCustomValidity('');
    confirm.setCustomValidity('');
  });
  mode.form.addEventListener('submit', async event => {
    event.preventDefault();
    box.value = '';
    const button = mode.form.querySelector('button[type=submit]');
    if (button.disabled) return;
    const token = mode.form.dataset.token;
    const message = byId('admin-save-status');
    message.textContent = '';
    if (mode.value === '2' && (pw.value || confirm.value || box.dataset.fixed !== '1')) {
      if (!/^[ -~]{6,64}$/.test(pw.value)) pw.setCustomValidity('Use 6 to 64 printable ASCII characters.');
      else if (pw.value !== confirm.value) confirm.setCustomValidity('The passwords must match.');
      if (!mode.form.reportValidity()) return;
      try {
        box.value = portal.seal(1, pw.value, portal.key(box.dataset.key));
      } catch {
        pw.setCustomValidity('Cannot encrypt this password. Reopen setup in a full browser.');
        mode.form.reportValidity(); return;
      }
    }
    if (!token) { HTMLFormElement.prototype.submit.call(mode.form); return; }
    button.disabled = true;
    try {
      const fields = new URLSearchParams(new FormData(mode.form));
      fields.set('portal_token',token); fields.set('portal_complete','1');
      const packet = portal.seal(3,fields.toString(),portal.key(box.dataset.key));
      const result = await portal.post('/save',{packet});
      portal.show(await result.text());
    } catch (e) {
      message.textContent = e.message || 'Unable to save. Sign in again.';
      message.scrollIntoView({block:'center'});
    } finally { button.disabled = false; }
  });
})();
</script>)JS");
}
