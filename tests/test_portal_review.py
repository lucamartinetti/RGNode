"""Run with pytest after installing playwright and running playwright install webkit."""

from pathlib import Path
from urllib.parse import parse_qs

import pytest

playwright = pytest.importorskip("playwright.sync_api")
ROOT = Path(__file__).resolve().parents[1]


def sample_page():
    # Exercise the actual embedded script offline. The form varies by board.
    tail = (ROOT / "PortalReview.h").read_text().split('R"HTML(')[1].split(')HTML"')[0]
    return """<!doctype html><meta name="viewport" content="width=device-width,initial-scale=1">
    <form id="setup" method="POST" action="/save">
    <label>Name</label><input name="node_name" value="Demo">
    <input type="password" name="psk"><input type="checkbox" name="psk_clear" value="1">
    <label>Host</label><input name="bb2_host">
    <label>Frequency (MHz)</label><input name="freq" value="869.525000">
    <label>Bandwidth</label><select name="bw">
      <option value="125000" selected>125 kHz</option><option value="250000">250 kHz</option>
    </select>
    <label>Spreading Factor</label><select name="sf">
      <option value="7" selected>SF7</option><option value="8">SF8</option>
    </select>
    <label>TX Power (dBm)</label><input type="number" min="2" max="28" name="txp" value="10">
    <label>IFAC</label><select name="ifac_en">
      <option value="0">Disabled</option><option value="1" selected>Enabled</option>
    </select>
    <label>Network Name</label><input name="ifac_name">
    <input name="ifac_pass" type="password"><input type="checkbox" name="ifac_pass_clear" value="1">
    <label>Setup WiFi</label><select name="setup_mode">
      <option value="0" selected>Open</option><option value="1">Random</option>
      <option value="2">A passphrase of my own</option>
    </select>
    <div id="setup-passphrase">
      <label for="setup-pass">Passphrase of my own (8 to 32 characters)</label>
      <input name="setup_pass" id="setup-pass" data-saved="1" type="password" minlength="8">
    </div>
    <label>Display Blanking</label><select name="disp_blank">
      <option value="1">1 minute</option><option value="5" selected>5 minutes</option>
    </select>""" + tail


@pytest.fixture
def portal():
    with playwright.sync_playwright() as pw:
        browser = pw.webkit.launch()
        page = browser.new_page(viewport={"width": 393, "height": 852}, is_mobile=True, has_touch=True)
        page.set_default_timeout(10000)
        posts = []
        errors = []
        page.on("pageerror", lambda error: errors.append(str(error)))

        def serve(route):
            if route.request.method == "POST":
                assert route.request.url == "http://setup.test/save"
                posts.append(parse_qs(route.request.post_data))
                route.fulfill(status=204)
            else:
                route.fulfill(content_type="text/html; charset=utf-8", body=sample_page())

        page.route("**/*", serve)
        page.goto("http://setup.test/")
        yield page, posts
        browser.close()
        assert not errors


def rows(page):
    return page.locator("#review tbody tr").evaluate_all(
        "rows => rows.map(row => Array.from(row.cells, cell => cell.textContent))"
    )


@pytest.mark.parametrize("width, height", [(393, 852), (1440, 900)])
def test_review_and_confirm_once(portal, width, height):
    page, posts = portal
    page.set_viewport_size({"width": width, "height": height})
    page.fill("[name=freq]", "869525000")  # Same value as the MHz default.
    page.select_option("[name=bw]", "250000")
    page.select_option("[name=sf]", "8")
    page.fill("[name=txp]", "14")
    page.select_option("[name=disp_blank]", "1")
    page.tap("#review-open")
    assert rows(page) == [
        ["Bandwidth", "125 kHz", "→", "250 kHz"],
        ["Spreading Factor", "SF7", "→", "SF8"],
        ["TX Power", "10 dBm", "→", "14 dBm"],
        ["Display Blanking", "5 minutes", "→", "1 minute"],
    ]
    assert page.locator("#review").evaluate("d => d.scrollWidth <= d.clientWidth && d.scrollHeight <= d.clientHeight")
    page.tap("#review-cancel")
    assert not page.is_visible("#review") and page.input_value("[name=txp]") == "14"
    page.fill("[name=txp]", "10")
    page.press("[name=node_name]", "Enter")
    assert len(rows(page)) == 3 and not posts
    with page.expect_response("**/save"):
        page.eval_on_selector("#review-save", "b => { b.click(); b.click(); }")
    assert len(posts) == 1 and posts[0]["bw"] == ["250000"] and posts[0]["txp"] == ["10"]


def test_secrets_and_untrusted_text(portal):
    page, posts = portal
    page.fill("[name=psk]", "example-one")
    page.check("[name=psk_clear]")
    page.fill("[name=ifac_pass]", "example-two")
    page.select_option("[name=setup_mode]", "2")
    page.fill("[name=setup_pass]", "example-three")
    page.select_option("[name=setup_mode]", "0")
    page.fill("[name=bb2_host]", "<b>demo</b>")
    page.tap("#review-open")
    assert rows(page) == [
        ["WiFi password", "Saved", "→", "Removed"],
        ["Backbone 3 host", "Not set", "→", "<b>demo</b>"],
        ["IFAC passphrase", "Saved", "→", "Replaced"],
    ]
    assert not page.locator("#review tbody b").count()
    page.tap("#review-close")
    page.select_option("[name=setup_mode]", "2")
    page.tap("#review-open")
    assert ["Setup passphrase", "Saved", "→", "Replaced"] in rows(page)
    assert "example-" not in page.inner_html("#review")
    page.keyboard.press("Escape")
    assert not page.is_visible("#review") and not posts


def test_no_changes_and_invalid_input(portal):
    page, posts = portal
    page.tap("#review-open")
    assert not page.is_visible("#review table")
    assert page.inner_text("#review-count") == "No settings have changed."
    page.tap("#review-cancel")
    page.fill("[name=txp]", "99")
    page.tap("#review-open")
    assert not page.is_visible("#review") and not posts


def test_ifac_without_name_or_passphrase_is_shown_off(portal):
    # The save handler turns IFAC off when neither is left.
    page, posts = portal
    page.check("[name=ifac_pass_clear]")
    page.tap("#review-open")
    assert rows(page) == [
        ["IFAC", "Enabled", "→", "Disabled"],
        ["IFAC passphrase", "Saved", "→", "Removed"],
    ]
    page.tap("#review-cancel")
    page.fill("[name=ifac_name]", "demo")
    page.tap("#review-open")
    assert ["IFAC", "Enabled", "→", "Disabled"] not in rows(page) and not posts


def test_saved_value_missing_from_a_list_is_a_change(portal):
    # With no option of its own the browser sends the first one.
    page, posts = portal
    page.eval_on_selector("[name=bw] option[selected]", "o => o.removeAttribute('selected')")
    page.tap("#review-open")
    assert rows(page) == [["Bandwidth", "Unknown", "→", "125 kHz"]] and not posts


def test_own_setup_passphrase_is_asked_for_when_none_is_saved(portal):
    page, posts = portal
    page.select_option("[name=setup_mode]", "2")
    page.tap("#review-open")
    assert page.is_visible("#review")  # One is saved: the mode alone can change.
    page.tap("#review-cancel")
    page.eval_on_selector("[name=setup_pass]", "p => p.removeAttribute('data-saved')")
    page.select_option("[name=setup_mode]", "0")
    page.select_option("[name=setup_mode]", "2")
    page.tap("#review-open")
    assert not page.is_visible("#review")
    page.fill("[name=setup_pass]", "example-four")
    page.tap("#review-open")
    assert ["Setup passphrase", "Not set", "→", "Set"] in rows(page) and not posts


def test_setup_passphrase_visibility_and_submission(portal):
    page, posts = portal
    mode = page.locator("[name=setup_mode]")
    passphrase = page.locator("[name=setup_pass]")
    label = page.locator("label[for=setup-pass]")
    assert not label.is_visible() and passphrase.is_disabled()
    mode.select_option("2")
    assert label.is_visible() and passphrase.is_enabled()
    passphrase.fill("example-fixed")
    mode.select_option("1")
    assert not label.is_visible() and passphrase.is_disabled()
    mode.select_option("2")
    assert passphrase.input_value() == "example-fixed"
    mode.select_option("1")
    page.tap("#review-open")
    assert rows(page) == [["Setup WiFi", "Open", "→", "Random"]]
    with page.expect_response("**/save"):
        page.tap("#review-save")
    assert len(posts) == 1 and posts[0]["setup_mode"] == ["1"]
    assert "setup_pass" not in posts[0]
