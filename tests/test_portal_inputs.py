"""Static checks on the captive-portal form. No board needed."""

import re
from pathlib import Path

PORTAL_SOURCE = Path(__file__).resolve().parent.parent / "FirewallConfig.h"


def _input_tag_source(source: str, field: str) -> str:
    # The tag is split across C string literals, so match up to its value attribute.
    match = re.search(rf"<input id='{field}'(.*?)value='", source, re.DOTALL)
    assert match, f"portal input {field} not found in {PORTAL_SOURCE.name}"
    return match.group(1)


def test_coordinate_inputs_offer_a_minus_key():
    # iOS's decimal and numeric keypads have no minus key, so a field that asks
    # for one cannot take a western or southern coordinate (issue #38).
    source = PORTAL_SOURCE.read_text()
    for field in ("advert_lat", "advert_lon"):
        tag = _input_tag_source(source, field)
        for keypad in ("decimal", "numeric"):
            assert f"inputmode='{keypad}'" not in tag, (
                f"{field} requests the {keypad} keypad, which has no minus key on iOS"
            )


def test_update_fields_are_saved_under_the_names_they_are_shown_with():
    source = PORTAL_SOURCE.read_text()
    assert "name='upd_en'" in source and 'arg("upd_en")' in source, "the page and the save handler disagree on upd_en"
    for field in ("upd_addr", "upd_key"):
        assert f"name='{field}" in source, f"the page has no {field} fields"
        assert f'String("{field}")' in source, f"the save handler does not read the {field} fields"
    # A key is 64 hex digits, and people paste it with spaces or colons: the field takes them.
    key_tag = re.search(r"<input id='upd_key(.*?)value='", source, re.DOTALL)
    assert key_tag and "maxlength='96'" in key_tag.group(1), "a release key field is too short for a key with separators"


def test_telemetry_fields_are_saved_under_the_names_they_are_shown_with():
    # A field the page shows under one name and the save handler reads under
    # another is saved as empty, with no error anywhere.
    source = PORTAL_SOURCE.read_text()
    for field in ("tlm_en", "tlm_hours", "tlm_nbr"):
        assert f"name='{field}'" in source, f"the page has no field {field}"
        assert f'arg("{field}")' in source, f"the save handler does not read {field}"
    assert "name='tlm_req" in source, "the page has no requester fields"
    assert 'String("tlm_req")' in source, "the save handler does not read the requester fields"
    # The page offers the announce intervals the save handler accepts (1 to 24 hours).
    choices = re.search(r"static const uint8_t choices\[\] = \{([^}]*)\};", source)
    assert choices, "the announce interval choices are not where they were"
    assert all(1 <= int(hours) <= 24 for hours in choices.group(1).split(","))


def _save_handler_source(source: str) -> str:
    match = re.search(r"static void config_handle_save\(\) \{\n(.*?)\n\}\n", source, re.DOTALL)
    assert match, f"config_handle_save not found in {PORTAL_SOURCE.name}"
    return match.group(1)


def check_frequency_is_refused_before_anything_is_saved(source: str):
    # A save with a frequency the node refuses must leave every setting as it
    # was. The handler runs top to bottom, so the refusal has to come before
    # the first thing that stores: the EEPROM, the firewall settings, the
    # battery guard, and the admin login's own setting where the portal has one.
    handler = _save_handler_source(source)
    parse = handler.find("frequency::parse(")
    assert parse >= 0, "the save handler does not check the frequency"
    refused = handler.find("return;", parse)
    assert refused >= 0, "the save handler does not stop at a frequency it refuses"
    stores = ("EEPROM.write(", "EEPROM.commit(", "eeprom_update(", "firewall_save_config(",
              "power_guard_settings_store(", "save_choice(")
    first = min((at, name) for name in stores if (at := handler.find(name)) >= 0)
    assert refused < first[0], f"{first[1]}...) runs before the frequency is checked: a refused save would still store"
    # Where the portal asks for a sign-in, only a signed-in save gets as far as being checked.
    allowed = handler.find("allow_save(")
    assert allowed < parse, "the frequency is checked before the save is known to be allowed"


def test_frequency_is_refused_before_anything_is_saved():
    check_frequency_is_refused_before_anything_is_saved(PORTAL_SOURCE.read_text())


def test_setup_access_fields_are_saved_under_the_names_they_are_shown_with():
    source = PORTAL_SOURCE.read_text()
    for field in ("setup_mode", "setup_pass"):
        assert f"name='{field}'" in source, f"the page has no field {field}"
        assert f'arg("{field}")' in source, f"the save handler does not read {field}"
    # The three choices the save handler knows (PortalAccess.h).
    select = re.search(r"<select name='setup_mode'>(.*?)</select>", source, re.DOTALL)
    assert select, "the setup access choice is not a select"
    assert re.findall(r"<option value='(\d)'", select.group(1)) == ["0", "1", "2"]


def test_the_setup_passphrase_is_never_sent_back():
    source = PORTAL_SOURCE.read_text()
    tag = re.search(r"<input name='setup_pass'(.*?)>\"\);", source, re.DOTALL)
    assert tag, "the setup passphrase field is not where it was"
    assert "type='password'" in tag.group(1)
    assert tag.group(1).endswith("' value=''"), "the setup passphrase field has a value"
    # What is stored is read for one thing on the page: whether there is one.
    page = source[source.index("static void config_send_html()"):source.index("static void config_handle_save()")]
    section = page[page.index("Setup access Section"):page.index("Options Section")]
    uses = re.findall(r"[^\n]*\.passphrase[^\n]*", section)
    assert len(uses) == 1 and "has_passphrase = portal_access::valid_passphrase(stored.passphrase);" in uses[0], uses
    assert not re.search(r"html \+=[^\n]*\bstored\b", section), "something stored goes into the page"


def test_a_setup_passphrase_is_checked_before_anything_is_stored():
    # A save that is refused changes nothing: the check comes before the first write.
    source = PORTAL_SOURCE.read_text()
    save = source[source.index("static void config_handle_save()"):source.index("static void config_handle_redirect()")]
    refuse = save.index("portal_access::Save::Refuse")
    first_write = min(save.index(write) for write in ("EEPROM.write(", "eeprom_update(", "_store(", "portal_access::save("))
    assert refuse < first_write, "something is stored before the setup passphrase is checked"
    assert "return;" in save[refuse:first_write], "a refused save goes on"
    # And the setup access is stored before the EEPROM image is committed.
    assert save.index("portal_access::save(") < save.index("EEPROM.commit()")


def test_the_access_point_starts_with_what_setup_access_says():
    source = PORTAL_SOURCE.read_text()
    starts = re.findall(r"WiFi\.softAP\(([^;]*)\)", source)
    assert starts == ["CONFIG_AP_SSID, config_portal_access.wifi_passphrase()"], starts


def test_no_page_is_served_when_the_access_point_is_not_as_asked():
    # Where a passphrase is asked for and the network does not ask for one,
    # the node restarts before the web server exists (PortalAccess.h, may_serve).
    source = PORTAL_SOURCE.read_text()
    start = source[source.index("void config_portal_start() {"):source.index("void config_portal_loop() {")]
    check = start.index("if (!portal_access::may_serve(config_portal_access, ap_started, ap_open)) {")
    server = start.index("config_server = new WebServer")
    assert start.index("WiFi.softAP(") < check < server, "the page is served before the access point is looked at"
    refused = start[check:server]
    assert "ESP.restart();" in refused and "WiFi.mode(WIFI_MODE_NULL);" in refused
    # What the driver says of the network is what is looked at.
    assert "ap_open = esp_wifi_get_config(WIFI_IF_AP, &ap_now) != ESP_OK || ap_now.ap.authmode == WIFI_AUTH_OPEN;" in start
