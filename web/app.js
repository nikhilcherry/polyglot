"use strict";

(() => {
  const $ = id => document.getElementById(id);
  const humanToken = document.querySelector('meta[name="polyglot-human"]').content;
  document.querySelector('meta[name="polyglot-human"]').remove();
  const stages = {teach: "Teach", predict: "Predict & lock", check: "Check", rule: "Rule"};
  const lightActions = new Map([["amma_light_on", "Turn on Amma’s light"], ["amma_light_off", "Turn off Amma’s light"]]);
  const esc = value => String(value ?? "").replace(/[&<>"']/g, c => ({"&":"&amp;", "<":"&lt;", ">":"&gt;", '"':"&quot;", "'":"&#39;"}[c]));
  const words = value => String(value ?? "").replaceAll("_", " ");
  const counts = (n, noun) => n + " " + noun + (n === 1 ? "" : "s");
  const memory = new WeakMap();
  let state = null;
  let live = false;
  let busy = false;
  let stage = "teach";
  let lastStage = "teach";
  let historyKey = null;
  let archive = null;
  let historyVersion = 0;
  let archiveVersion = 0;
  let diagnosticsConnection = null;
  let acRequest = null;

  // Preserve keyboard focus and open disclosures during unrelated snapshots.
  function fill(element, html) {
    const target = typeof element === "string" ? $(element) : element;
    if (memory.get(target) === html) return;
    const opened = [...target.querySelectorAll("details[open][data-detail]")].map(d => d.dataset.detail);
    const focused = target.contains(document.activeElement) ? document.activeElement.id : null;
    target.innerHTML = html;
    for (const detail of target.querySelectorAll("details[data-detail]")) {
      if (opened.includes(detail.dataset.detail)) detail.open = true;
    }
    if (focused && $(focused)) $(focused).focus({preventScroll:true});
    memory.set(target, html);
  }
  function message(id, value) {
    const box = $(id);
    box.textContent = value;
    box.hidden = !value;
  }
  function headline() {
    const lock = state?.experiment?.lock;
    $("headline").textContent = stage === "check" && lock ? lock.temperature + "°C prediction" :
      ({teach:"Read the remote.", predict:"Choose a temperature.", check:"Check the first press.", rule:"Light rules.", backup:"The call button."})[stage];
  }
  function setStage(next, focus = false) {
    if (next !== "backup") lastStage = next;
    stage = next;
    document.body.dataset.stage = next;
    headline();
    for (const id of [...Object.keys(stages), "backup"]) $(id).hidden = next !== id;
    for (const button of $("steps").querySelectorAll("button")) {
      if (button.dataset.stage === next) button.setAttribute("aria-current", "step");
      else button.removeAttribute("aria-current");
    }
    $("change-mode").textContent = next === "backup" ? "Return to experiment ↗" : "Call-button backup ↗";
    if (focus) {
      $(next + "-title").tabIndex = -1;
      $(next + "-title").focus({preventScroll:true});
    }
  }

  function lockInfo(lock) {
    return '<div class="commit"><span>Locked <time>' + esc(lock.utc) + '</time> · through capture #' + esc(lock.seq) +
      '</span><span class="hash">SHA-256 ' + esc(lock.lock_hash) + '</span></div>';
  }

  // Each byte has the prediction above the corresponding received byte. The
  // two travel together when a wide frame wraps. Keep part boundaries intact.
  function frameRows(predicted, actual, absent = "waiting") {
    const size = Math.max(predicted.length, actual?.length || 0);
    let html = "";
    for (let p = 0; p < size; p++) {
      const expected = predicted[p] || "";
      const received = actual?.[p] || "";
      const width = Math.max(expected.length, received.length);
      const differences = [];
      const bytes = [];
      for (let offset = 0; offset < width; offset += 8) {
        let top = "", bottom = "";
        for (let bit = offset; bit < Math.min(width, offset + 8); bit++) {
          const differs = actual != null && expected[bit] !== received[bit];
          if (differs) differences.push(bit + 1);
          const digit = value => differs ? '<b class="bit-diff">' + esc(value) + '</b>' : esc(value);
          top += digit(expected[bit] ?? "–");
          bottom += digit(actual == null ? "·" : received[bit] ?? "–");
        }
        bytes.push('<div class="byte"><span aria-label="Locked ' + esc(expected.slice(offset, offset+8) || "absent") + '">' + top +
          '</span><span class="' + (actual == null ? "placeholder" : "") + '" aria-label="Heard ' +
          esc(actual == null ? absent : received.slice(offset, offset+8) || "absent") + '">' + bottom + '</span></div>');
      }
      html += '<div class="part"><h3>Part ' + (p+1) + ' · ' + counts(expected.length, "locked bit") +
        (actual == null ? "" : " / " + counts(received.length, "received bit")) + '</h3><div class="bit-block">' +
        bytes.join("") + '</div>' + (differences.length ? '<p class="diff-summary">× Different positions (1-based) · ' +
          differences.join(", ") + '</p>' : "") + '</div>';
    }
    return '<div class="frames">' + html + '</div>';
  }

  function statusText(a) {
    if (!a) return "Ready to check";
    if (a.status === "cancelled" && a.reason === "stopped_before_first_press") return "Stopped before first press";
    return a.result || ({arming:"Arming…", armed:"Waiting for first press", closing:"Checking release…"}[a.status] ?? words(a.status));
  }
  function statusClass(a) {
    if (a?.result === "MATCH") return "ok";
    return a?.result ? "fail" : "accent";
  }
  function priorAttempts(checks, lock) {
    if (checks.length < 2) return "";
    const totals = new Map();
    for (const attempt of checks.slice(0, -1)) {
      const label = statusText(attempt);
      totals.set(label, (totals.get(label) || 0) + 1);
    }
    const summary = [...totals].map(([label, n]) => n + " " + esc(label)).join(" · ");
    return '<p class="prior-attempts">Earlier checks · <strong>' + summary +
      '</strong> · <a href="#check-' + esc(lock.lock_hash) + '">Full bit-by-bit history</a></p>';
  }
  function checkReason(attempt, large) {
    if (!attempt?.reason) return "";
    if (attempt.reason === "stopped_before_first_press") return "A person stopped this check. Node A received no press to compare.";
    if (!large) return words(attempt.reason);
    if (attempt.result === "MATCH" && attempt.actual) {
      const bits = attempt.actual.reduce((total, part) => total + part.length, 0);
      const match = bits === 1 ? "The bit matches" : "All " + bits + " bits match";
      return match + " across " + counts(attempt.actual.length, "part") + ".";
    }
    if (attempt.result === "MISMATCH") return "The first press differs from the lock. Changed positions are double-underlined.";
    if (attempt.result === "INVALID: ALREADY HEARD") return "Node A heard this first-press signal earlier in this experiment.";
    return words(attempt.reason);
  }
  function attemptView(lock, attempt, idx, large, invalid) {
    return '<div class="' + (large ? "current-check" : "attempt") + '"><p class="eyebrow">' +
      esc(lock.temperature) + '°C · ' + (attempt ? "Attempt " + (idx+1) : "Prediction locked") +
      (attempt?.seq != null ? ' · first capture #' + esc(attempt.seq) : "") +
      '</p><p class="' + (large ? "result " : "draft-status ") + (invalid ? "fail" : statusClass(attempt)) + '">' +
      esc(statusText(attempt)) + '</p>' + (invalid ? '<p class="fail">Invalid experiment record.</p>' : "") +
      (attempt?.result === "BAD CAPTURE" && !attempt.actual ? '<p>No reliable first-press bits to compare.</p>' : "") + (attempt?.reason ? '<p>' + esc(checkReason(attempt, large)) + '</p>' : "") +
      frameRows(lock.parts, attempt?.actual, attempt?.status === "cancelled" ? "no press" : "waiting") +
      (large ? lockInfo(lock) : "") + '</div>';
  }
  function selectedNumber(id) {
    const field = $(id);
    return field.validity.valid && Number.isInteger(field.valueAsNumber) ? field.valueAsNumber : null;
  }
  function judgeEligible(exp) {
    const t = selectedNumber("judge-temp");
    const taught = exp?.taught ?? [];
    const complete = taught.filter(row => row.complete).map(row => row.temperature);
    return complete.length >= 3 && t != null && t > Math.min(...complete) && t < Math.max(...complete) &&
      !taught.some(row => row.temperature === t);
  }
  function renderExperiment(exp) {
    $("exp-status").textContent = words(exp?.status || "No session");
    const taught = exp?.taught || [];
    const complete = taught.filter(row => row.complete).map(row => row.temperature);
    fill("teach-progress", '<h3>Confirmed presses</h3>' + (taught.length ? '<div class="chips">' + taught.map(row =>
      '<span class="chip">' + esc(row.temperature) + '°C · ' + row.seqs.length + '/2</span>').join("") + '</div>' :
      '<p class="note">No temperatures taught yet.</p>'));
    const r = exp?.request;
    let capture = "";
    if (r) {
      capture = '<strong>' + esc(r.temperature) + '°C · ' + esc(words(r.status)) + '</strong>' +
        (r.seq == null ? "" : ' · capture #' + esc(r.seq));
      if (r.status === "waiting") capture += '<p>Check the remote display, uncover and press once.</p>';
      if (r.status === "confirmed") capture += '<p>Label saved. Request the next independent press when ready.</p>';
      if (r.status === "captured") capture += '<p>Verify the temperature on the remote display and release for at least 700 ms.</p>' +
        '<button id="confirm" class="primary" data-command="confirm" data-request="' + esc(r.request_id) +
        '" data-seq="' + esc(r.seq) + '" data-temp="' + esc(r.temperature) + '">I saw ' + esc(r.temperature) + '°C · confirm capture #' + esc(r.seq) + '</button>';
      if (r.status === "ambiguous") capture += '<p>Release the remote and request a new press.</p>';
    }
    fill("capture", capture);
    fill("judge-limits", complete.length >= 3 ? '<p>Taught · ' + complete.map(t => esc(t) + '°C').join(" / ") +
      '</p><p class="note">Choose inside ' + Math.min(...complete) + '–' + Math.max(...complete) + '°C. Node A checks its entire capture record before locking.</p>' :
      '<p class="note">Waiting for three complete taught temperatures.</p>');
    const s = exp?.solution;
    fill("solution", s ? '<div class="message"><strong>' + esc(s.status) + ' · ' + esc(s.temperature) + '°C</strong>' +
      (s.reason ? '<p>' + esc(s.reason) + '</p>' : "") +
      (s.next_temperature != null ? '<p>Next temperature to teach · ' + esc(s.next_temperature) + '°C</p>' : "") + '</div>' : "");
    const lock = exp?.lock;
    fill("prediction-lock", lock ? '<p class="result accent">' + esc(lock.temperature) + '°C locked</p>' +
      frameRows(lock.parts, null) + lockInfo(lock) : "");
    const checks = lock ? exp.attempts[lock.lock_hash] || [] : [];
    fill("comparison", lock ? priorAttempts(checks, lock) + attemptView(lock, checks.at(-1), checks.length-1, true, exp.status === "invalid") :
      '<p class="lead">Lock the judge’s chosen temperature before arming the first press.</p>');
    $("stream").textContent = exp ? ('Node A · ' + words(exp.status).toUpperCase() + ' · ' + counts(exp.heard.length, "capture") +
      (exp.reason ? ' · ' + words(exp.reason) : '')) : 'Node A · no experiment open';
  }
  function renderDrafts() {
    const drafts = state?.drafts || [];
    const html = [...drafts].reverse().map(d => {
      const action = lightActions.get(d.action);
      const verified = d.status === "active" && d.outcome === "confirmed" && live && state.connected;
      const label = verified ? "Active on node" : d.status === "active" ? "Unverified" : words(d.status);
      const color = verified ? "ok" : ["failed","rejected","drift","unverified"].includes(label) || d.outcome === "unknown" ? "fail" : "accent";
      return '<article class="draft"><p class="draft-status ' + color + '">' + esc(label) +
        (d.outcome && (d.status !== "active" || verified) ? ' · ' + esc(words(d.outcome)) : "") + '</p><p>' + esc(d.source) +
        '</p><p class="readback"><strong>' + esc(action || "Unrecognized light action") + '</strong><br>' + esc(d.readback) + '</p>' +
        (d.rows ? '<p class="note">' + d.rows.map(row => esc(row.temperature) + '°C ' + esc(row.source)).join(" · ") + '</p>' : "") +
        (d.status === "pending" ? '<div class="controls">' + (action ? '<button class="primary" id="approve-' + esc(d.id) + '" data-draft="' + esc(d.id) +
          '" data-command="approve">Approve &amp; save on Node A</button>' : "") + '<button id="reject-' + esc(d.id) + '" data-draft="' + esc(d.id) +
          '" data-command="reject">Reject draft</button></div>' : "") + '</article>';
    }).join("");
    fill("drafts", (state?.experiment && !state.experiment.stopped ? '<p class="note">Stop the experiment before approving a draft.</p>' : "") +
      (html || '<p class="note">Waiting for a rule draft.</p>'));
    const signals = state?.signals || [];
    fill("exact-state", signals.length ? signals.map(s => '<p><strong>' + esc(words(s.name)) + ' · ' +
      esc(words(s.status)) + '</strong> · ' + esc(s.captures) + '/2 presses' +
      (s.code ? ' · <span class="mono">' + esc(s.code.proto) + ' ' + esc(s.code.bits) + ' bit ' + esc(s.code.value) + '</span>' : "") + '</p>').join("") :
      '<p class="note">No exact button taught yet.</p>');
  }
  function renderActivity() {
    const events = state?.activity || [];
    const last = events.filter(e => e.kind === "fire").at(-1);
    const fresh = live && state?.connected;
    const title = !fresh ? "Readback unavailable" : !last ? "Awaiting action" : last.stage === "confirmed" ?
      "Bulbs " + (last.action === 240 ? "on" : "off") + " · confirmed" : words(last.stage);
    fill("light", '<strong class="' + (fresh && last?.stage === "confirmed" ? "ok" :
      ["failed","unknown"].includes(last?.stage) ? "fail" : "") + '">' + esc(title) + '</strong>' +
      (last ? '<p class="note">' + esc(last.source) + ' · ' + esc(last.utc) + '</p>' +
        (last.error ? '<p>' + esc(words(last.error)) + '</p>' : "") : ""));
    fill("activity", [...events].reverse().map(e => '<li><strong>' + esc(e.source) + ' · ' + esc(e.kind === "fire" ? words(e.stage) : words(e.kind)) +
      '</strong> · ' + esc(e.utc) + (e.request_id ? ' · request ' + esc(e.request_id) + ' · rule ' + esc(e.rule) : '') +
      (e.code ? ' · ' + esc(e.code.proto) + ' / ' + esc(e.code.value) + (e.repeat ? ' · repeat' : '') : '') +
      (e.error ? ' · ' + esc(words(e.error)) : '') + '</li>').join("") || '<li>Waiting for activity.</li>');
  }
  function journalExperiment() {
    return $("history").value ? archive : state?.experiment;
  }
  function renderJournalDetail(detail, exp) {
    const content = detail.lastElementChild;
    if (!detail.open || !exp) {
      fill(content, "");
      return;
    }
    if (detail.dataset.detail === "captures") {
      fill(content, exp.heard.map(c => '<li><b>Capture #' + esc(c.seq) + '</b> · ' +
        (c.temperature == null ? 'Unlabelled' : esc(c.temperature) + '°C confirmed') + ' · ' + esc(c.start_ms) + '–' +
        esc(c.end_ms) + ' ms' + (c.overflow ? ' · OVERFLOW' : '') + (c.capture_loss ? ' · CAPTURE LOSS' : '') + '</li>').join(""));
      return;
    }
    const lock = exp.locks[detail.dataset.lockIndex];
    const checks = exp.attempts[lock.lock_hash] || [];
    fill(content, lockInfo(lock) + (checks.length ? checks.map((a,idx) =>
      attemptView(lock,a,idx,false,exp.status === "invalid")).join("") : frameRows(lock.parts,null)));
  }
  function renderJournal() {
    const exp = journalExperiment();
    if (!exp) {
      fill("records", $("history").value ? "" : '<p class="note">Start an experiment to record captures and checks.</p>');
      return;
    }
    const locks = exp.locks || [];
    fill("records", '<p class="note">' + (state?.simulated ? "SIMULATED · " : "") + esc(exp.status.toUpperCase()) +
      (exp.reason ? ' · ' + esc(words(exp.reason)) : "") + ' · session <span class="hash">' + esc(exp.id) +
      '</span></p><details data-detail="captures"><summary>' + counts(exp.heard.length,"capture") +
      ' heard by Node A</summary><ol class="records-list"></ol></details>' +
      locks.map((lock,i) => {
        const checks = exp.attempts[lock.lock_hash] || [];
        return '<details id="check-' + esc(lock.lock_hash) + '" data-detail="' + esc(lock.lock_hash) + '" data-lock-index="' + i + '"><summary>Lock ' + (i+1) + ' · ' +
          esc(lock.temperature) + '°C · ' + counts(checks.length,"attempt") +
          (checks.length ? ' · ' + checks.map(statusText).map(esc).join(' / ') : '') + '</summary><div class="lock-record"></div></details>';
      }).join(""));
    for (const detail of $("records").querySelectorAll("details[open]")) renderJournalDetail(detail, exp);
  }

  async function refreshHistory() {
    const version = ++historyVersion;
    try {
      const res = await fetch("/api/history");
      if (!res.ok) throw Error();
      const body = await res.json();
      if (version !== historyVersion) return;
      const select = $("history");
      const before = select.value;
      const options = body.experiments.filter(row => row.id !== state?.experiment?.id).map(row =>
        new Option(row.id.slice(0,10) + ' · ' + words(row.status) + ' · ' + counts(row.attempt_count,"attempt"), row.id));
      select.replaceChildren(new Option("Current session",""), ...options);
      if (options.some(o => o.value === before)) select.value = before;
      renderJournal();
    } catch {
      if (version === historyVersion) {
        historyKey = null;
        message("history-status","Session index unavailable.");
      }
    }
  }
  async function selectHistory() {
    const version = ++archiveVersion;
    const id = $("history").value;
    archive = null;
    message("history-status", id ? "Loading archived session…" : "");
    renderJournal();
    if (!id) return;
    try {
      const res = await fetch("/api/history/" + encodeURIComponent(id));
      if (!res.ok) throw Error();
      const body = await res.json();
      if (version !== archiveVersion || id !== $("history").value) return;
      archive = body.experiment;
      message("history-status","Read-only archive. Stage controls above operate on the current session.");
      renderJournal();
    } catch {
      if (version === archiveVersion) message("history-status","Archived record unavailable.");
    }
  }
  function ruleApprovalIssue() {
    const storage = state?.rule_storage;
    if (storage?.store_state === "unprovisioned") return "Stored light rules require provisioning on Node A.";
    if (storage?.store_state === "corrupt") return "Node A reports corrupt rule storage. Rule approval is unavailable.";
    if (storage && !storage.execution_enabled) return "Node A reports that rule execution is disabled.";
    if (!storage && state?.drift.some(d => ["node_storage_unavailable", "node_execution_disabled"].includes(d))) {
      return "Rule approval is unavailable on Node A.";
    }
    return "";
  }
  function enableControls() {
    const e = state?.experiment;
    const can = live && !!state?.connected && !busy;
    const running = e?.status === "running";
    const open = e && !e.stopped;
    const current = e?.lock ? e.attempts[e.lock.lock_hash]?.at(-1) : null;
    const pending = ["arming","armed","closing"].includes(current?.status) || ["captured","arming","waiting"].includes(e?.request?.status);
    const typed = selectedNumber("teach-temp");
    const call = state?.signals.find(s => s.name === "call_button");
    const canUse = {
      start:!open, request:running && !e.training_frozen && !pending && typed != null && !e.taught.some(r => r.complete && r.temperature === typed),
      confirm:running, solve:running && !pending && selectedNumber("judge-temp") != null,
      lock:running && !pending && judgeEligible(e), arm:running && e.lock && !pending, stop:open,
      learn:!open && !["waiting","learned"].includes(call?.status), exact:call?.status === "learned",
      approve:!open && !ruleApprovalIssue(), reset:!open, "press-temp":selectedNumber("remote-temp") != null,
    };
    for (const b of document.querySelectorAll("[data-command],[data-sim]")) {
      b.disabled = !can || (Object.hasOwn(canUse,b.dataset.command) && !canUse[b.dataset.command]);
    }
  }
  function announce() {
    const exp = state?.experiment;
    const request = exp?.request;
    const lock = exp?.lock;
    const attempt = lock && exp.attempts[lock.lock_hash]?.at(-1);
    const latestDraft = state?.drafts.at(-1);
    const exact = state?.signals.find(s => s.name === "call_button");
    const lines = {
      teach:request ? request.temperature + " degrees, capture " + request.status : words(exp?.status),
      predict:exp?.solution?.status,
      check:lock ? lock.temperature + " degrees. " + statusText(attempt) : "",
      rule:latestDraft ? "Rule " + words(latestDraft.status) + " " + words(latestDraft.outcome) : "",
      backup:exact ? words(exact.status) + ", " + exact.captures + " of two presses" : "",
    };
    const text = lines[stage] || "";
    if ($("stage-feedback").textContent !== text) $("stage-feedback").textContent = text;
  }
  function interruptedExperiment() {
    return state?.experiment?.status === "invalid" && !state.experiment.stopped;
  }
  function renderDiagnostics() {
    const connected = live && state?.connected;
    let guidance = "Connect Node A to receive and teach remote presses.";
    if (connected) {
      guidance = interruptedExperiment() ?
        "You can still read the infrared receiver under Node activity & maintenance." :
        "Use Node A’s infrared receiver to teach a button or record an experiment. Check the remote display, aim at Node A and press once. Release fully between presses.";
    }
    $("physical-receiver").textContent = guidance;
    message("physical-rules", connected ? ruleApprovalIssue() : "");
    const storage = connected ? state.rule_storage : null;
    // Older AC-capable daemons expose connection status without a storage generation.
    const connection = connected ? (storage?.connection_id ?? "connected") : null;
    if (connection !== diagnosticsConnection) {
      diagnosticsConnection = connection;
      acRequest = null;
      message("ac-readback", "");
    }
    $("rule-storage").textContent = storage ?
      "Rule storage · " + storage.store_state + ". Rule execution enabled · " + storage.execution_enabled + "." :
      "Rule storage readback unavailable.";
    $("read-ac").disabled = !connected || acRequest !== null;
  }
  async function readAc() {
    if ($("read-ac").disabled) return;
    const request = {};
    acRequest = request;
    $("read-ac").disabled = true;
    message("ac-readback", "Reading the node’s infrared receiver…");
    try {
      const response = await fetch("/api/ac");
      const body = await response.json();
      if (acRequest !== request) return;
      if (response.ok && body.ok) {
        const {last_seen: seen, captures, last_timing_count: timings} = body.ac;
        let decoded = captures ? "No Coolix code decoded yet." : "No infrared captures yet.";
        if (seen) {
          const setting = seen.power === "cool" ? "cool " + seen.temperature + "°C" :
            seen.power === "off" ? "power off" : "unrecognized setting";
          decoded = "Latest Coolix code · " + seen.state + " (" + setting + ").";
        }
        message("ac-readback", decoded + " Captures · " + captures + ". Timings in latest capture · " + timings + ".");
      } else if (body.error === "busy" && state?.experiment?.status === "running") {
        message("ac-readback", "The receiver is busy recording. Follow incoming presses in the Signal journal.");
      } else {
        message("ac-readback", "AC infrared status unavailable · " + words(body.error || "unknown_result") + ".");
      }
    } catch {
      if (acRequest === request) message("ac-readback", "AC infrared status unavailable.");
    } finally {
      if (acRequest === request) {
        acRequest = null;
        renderDiagnostics();
      }
    }
  }
  function render() {
    $("source").textContent = state ? state.simulated ? "SIMULATED" : "PHYSICAL NODE" : "Source pending";
    $("connection").textContent = !live ? "Link offline" : state?.connected ?
      (state.build === "one-node" ? "ONE-NODE BACKUP" : "Node A connected") : "Node disconnected";
    const alerts = [];
    if (!live) alerts.push("Live connection unavailable. Displayed records are the last received.");
    else if (!state?.connected) alerts.push("Node disconnected. Saved rule status is unverified.");
    if (state?.drift.length) alerts.push("Node storage drift · " + state.drift.map(words).join(", "));
    if (state?.experiment?.status === "invalid") alerts.push("Invalid capture stream · " + words(state.experiment.reason));
    if (interruptedExperiment()) {
      const recovery = live && state.connected ? "Choose Stop experiment" : "Once reconnected, choose Stop experiment";
      alerts.push(recovery + " before teaching a button or starting another experiment.");
    }
    message("health",alerts.join("  "));
    $("simulator").hidden = !state?.simulated;
    $("physical").hidden = !state || state.simulated;
    headline();
    renderExperiment(state?.experiment);
    renderDrafts();
    renderActivity();
    renderDiagnostics();
    renderJournal();
    enableControls();
    announce();
  }

  const errors = {
    forbidden:"Page authorization expired. Reload this page.",
    release_remote:"Release the remote for at least 700 ms, then retry.",
    already_heard:"Lock refused. Node A already heard that signal during this experiment.",
    unclassifiable_prefix:"Lock refused. An earlier capture cannot be ruled out.",
    abstained:"The solver abstained. Read its reason before continuing.",
    unsupported_sentence:"Unsupported sentence. Use one taught button or one AC range and one light action.",
    stop_experiment_first:"Stop the experiment before approving.",
  };
  async function mutate(path, data) {
    let res;
    try {
      res = await fetch(path, {method:"POST", headers:{"Content-Type":"application/json","X-Polyglot-Human":humanToken},
        body:JSON.stringify(data)});
    } catch { throw Error("Connection interrupted. The action outcome is unknown."); }
    const body = await res.json().catch(() => ({}));
    if (!res.ok || !body.ok) {
      const code = body.error;
      throw Error(Object.hasOwn(errors,code) ? errors[code] :
        (typeof code === "string" && /^[a-z_]{1,64}$/.test(code) ? words(code) : "Could not verify the action outcome."));
    }
    return body;
  }
  async function act(b) {
    if (b.disabled || busy || !live) return;
    const cmd = b.dataset.command;
    const temp = selectedNumber("judge-temp");
    const routes = {
      start:["/api/experiment/start",{}], stop:["/api/experiment/stop",{}],
      request:["/api/experiment/capture",{temperature:selectedNumber("teach-temp")}],
      confirm:["/api/experiment/confirm",{request_id:b.dataset.request, seq:Number(b.dataset.seq),temperature:Number(b.dataset.temp)}],
      solve:["/api/experiment/solve",{temperature:temp}], lock:["/api/prediction/lock",{temperature:temp}],
      arm:["/api/prediction/check",{}], learn:["/api/learn",{name:"call_button"}],
      parse:["/api/parse",{text:$("sentence").value}], exact:["/api/parse",{text:"When the call button is pressed, turn on Amma's light"}],
      "press-temp":["/api/sim/press",{temperature:selectedNumber("remote-temp")}], "press-call":["/api/sim/press",{button:"call_button"}],
      off:["/api/send",{name:"amma_light_off"}], reset:["/api/reset",{}],
    };
    if (cmd === "approve" || cmd === "reject") routes[cmd] = ["/api/drafts/" + b.dataset.draft + "/" + cmd,{}];
    const route = b.dataset.sim ? ["/api/sim/press",{button:b.dataset.sim}] : routes[cmd];
    if (!route) return;
    busy = true;
    enableControls();
    message("notice", cmd === "approve" ? "Approval submitted. Waiting for Node A to verify the save." : "");
    if (cmd === "reset") message("reset-result","Waiting for Node A to verify the reset.");
    try {
      const result = await mutate(...route);
      if (cmd === "exact") setStage("rule",true);
      if (cmd === "lock") setStage("check",true);
      if (cmd === "reset") message("reset-result", result.reset === "confirmed" ? "Node A confirmed the reset." : "Reset outcome unknown.");
      if (cmd === "approve") message("notice","");
    } catch (err) {
      message("notice",err.message);
      if (cmd === "reset") message("reset-result","Reset unconfirmed · " + err.message);
    } finally {
      busy = false;
      enableControls();
    }
  }
  $("steps").innerHTML = Object.entries(stages).map(([id,name],i) => '<button data-stage="' + id + '"><span class="stage-num">0' +
    (i+1) + '</span>' + esc(name) + '</button>').join("");
  document.addEventListener("click", event => {
    const b = event.target.closest("button");
    if (b?.dataset.stage) setStage(b.dataset.stage);
    else if (b?.dataset.command || b?.dataset.sim) act(b);
  });
  $("change-mode").onclick = () => setStage(stage === "backup" ? lastStage : "backup",true);
  $("comparison").addEventListener("click", event => {
    const link = event.target.closest("a");
    if (!link) return;
    if ($("history").value) {
      $("history").value = "";
      selectHistory();
    }
    const details = $(link.hash.slice(1));
    if (details) {
      details.open = true;
      renderJournalDetail(details, journalExperiment());
      details.querySelector("summary").focus();
    }
  });
  $("history").onchange = selectHistory;
  $("read-ac").onclick = readAc;
  $("records").addEventListener("toggle", event => {
    if (event.target.matches("details[data-detail]")) renderJournalDetail(event.target, journalExperiment());
  }, true);
  for (const id of ["judge-temp","teach-temp","remote-temp"]) $(id).oninput = enableControls;
  for (const [id, delta] of [["cooler",-1],["warmer",1]]) {
    $(id).onclick = () => {
      const field = $("remote-temp");
      field.value = Math.max(16,Math.min(30,(selectedNumber("remote-temp") ?? 24) + delta));
      enableControls();
    };
  }

  function connect() {
    const socket = new WebSocket("ws://" + location.host + "/ws");
    socket.onmessage = event => {
      state = JSON.parse(event.data);
      live = true;
      render();
      const key = state.experiment?.id ?? "";
      if (key !== historyKey) {
        historyKey = key;
        refreshHistory();
      }
    };
    socket.onclose = () => {
      live = false;
      historyKey = null;
      render();
      window.setTimeout(connect,1200);
    };
  }
  setStage("teach");
  enableControls();
  connect();
})();
