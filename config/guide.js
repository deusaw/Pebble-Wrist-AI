/* Evo setup guide. No libraries, network requests, credential copies or auto-save. */
(function() {
  'use strict';
  var STORAGE_KEY = 'wrist_ai_evo_guide_last_shown_v1';
  var OPTOUT_KEY = 'wrist_ai_evo_guide_auto_disabled_v1';
  var WEEK_MS = 7 * 24 * 60 * 60 * 1000;
  function shouldShow(last, now) {
    var stamp = Number(last);
    return !isFinite(stamp) || stamp <= 0 || stamp > now || now - stamp >= WEEK_MS;
  }
  var steps = [
    {title:'A fresh start, one step at a time.', help:'First connect an AI provider, then choose how Evo looks and works. Optional features can stay exactly as they are. Nothing is sent to the watch until you tap Save Settings.', kind:'Welcome'},
    {title:'Choose your AI provider.', anchor:'mode_openrouter', fields:['mode_openrouter'], kind:'Required', help:'Choose the service that issued your API key. OpenRouter and AIHubMix have ready-made endpoints. For Custom API, enter the full OpenAI-compatible chat completions URL.'},
    {title:'Connect with your API key.', anchor:'api_key', fields:['api_key'], kind:'Required', help:'Paste a key from your selected provider. If a key is already saved, leave this field blank to keep it. Evo does not copy your key into this guide or its reminder storage.'},
    {title:'Choose a model.', anchor:'model_input', fields:['model_input'], kind:'Required', help:'Enter a model ID offered by your provider and tap +. Select one active model. You can keep up to five models for switching on the watch. A model ID is not an API key.'},
    {title:'Shape your AI replies.', anchor:'system_message', kind:'Optional', help:'Keep the default prompt or describe the replies you prefer. Web Search only works with OpenRouter. Location is a separate privacy choice; leave it off unless you want location context sent to your AI provider.'},
    {title:'Make Evo easy to read.', anchor:'font_size_s', fields:['font_size_s','theme_grid'], kind:'Optional', help:'Choose a reply size and an accent. The watch keeps white Evo pages. Random chooses an accent when Evo opens; a fixed color stays consistent.'},
    {title:'Choose your watch shortcuts.', anchor:'auto_dictation', fields:['auto_dictation','controls_visible','font_bold','enable_surprise'], kind:'Optional', help:'Review listening on launch, the watch Controls guide, bold replies and Surprise Me. Leave these as they are if you are unsure. Turning on a feature is not required to finish this guide.'},
    {title:'Plan your day, with your permission.', anchor:'timeline_enabled', kind:'Optional', help:'Timeline lets Evo create events and reminders. Health context sends selected activity and sleep information to your AI provider. These are independent choices; enable only what you actually want to share or use.'},
    {title:'Connect Todoist, if you use it.', anchor:'todoist_token', fields:['todoist_enabled','todoist_token'], kind:'Optional', help:'Enable two-way sync only if you want your tasks linked to Todoist. Paste a Todoist API token, or keep the saved token by leaving its field blank. Otherwise leave sync off and continue.'},
    {title:'Choose where tasks sync.', anchor:'todoist_project_id', fields:['todoist_project_id','todoist_sync_interval','todoist_test','todoist_test_status'], kind:'Optional', help:'A dedicated Todoist project keeps your tasks separate. Choose a background interval only if you need it. The connection test can use a newly entered token; testing a saved token closes and reopens settings, so save any edits first. A connection test is not required to continue.'},
    {title:'Give replies a voice.', anchor:'tts_api_key', kind:'Optional', help:'Spoken replies need a separate Google Cloud TTS key, not your AI key. Keep the default speed and quality to start. Duo playback is experimental and can stay off. Skip this if you only want to read replies.', available:function(){return document.getElementById('voice_wrap').style.display !== 'none';}},
    {title:'Review your privacy choice.', anchor:'analytics_enabled', kind:'Optional', help:'Read the activity-count description before deciding. This is independent of AI, Todoist, location and health. This guide never changes any privacy toggle on your behalf.'},
    {title:'Keep useful long-term memory.', anchor:'memory_markdown', kind:'Optional', help:'Memory helps Evo remember stable preferences. You can leave it unchanged. Do not put passwords or keys here. Use one “- key: stable fact” per line; the editor checks the item and size limits before saving.'},
    {title:'Find your tasks and notes.', anchor:'note_config_list', kind:'Optional', help:'This is where you can review and edit items already stored in Evo. You do not need to create, complete or delete anything to set up the app. Continue to keep your current items.'},
    {title:'Keep your conversations organised.', anchor:'chat_list', kind:'Optional', help:'Review your chats, switch the active conversation or export one when needed. No chat needs to be deleted for setup. Continue to leave everything as it is.'},
    {title:'Your data stays yours.', anchor:'clear_all', fields:[], kind:'Safety', help:'Data and keys contains destructive actions, not setup requirements. There is nothing to delete here. These controls are hidden during the guide so you can finish without accidentally removing a key or conversation.'},
    {title:'Ready to save.', kind:'Review', help:'Review these choices, then tap Save Settings to send your edits back to Evo. Key present means configured, not tested. If you only explored the guide, Skip Guide returns to the full page without saving.'}
  ];
  steps = steps.filter(function(step) { return !step.available || step.available(); });
  var panel = document.getElementById('setup_guide');
  var index = 0, active = false, previousOpen = [], shownAt = 0;
  var sections = Array.prototype.slice.call(document.querySelectorAll('details.section-card'));
  function byId(id) { return document.getElementById(id); }
  function sectionFor(id) { return byId(id).closest('details.section-card'); }
  function topChild(element, section) {
    var body = section.querySelector('.section-body');
    while (element && element.parentNode !== body) element = element.parentNode;
    return element;
  }
  function clearStep() {
    document.querySelectorAll('.guide-field-hidden').forEach(function(el) { el.classList.remove('guide-field-hidden'); });
    sections.forEach(function(section) { section.classList.remove('guide-current'); });
  }
  function review() {
    var list = byId('guide_review');
    list.textContent = '';
    var values = [
      'AI provider: ' + ({openrouter:'OpenRouter',aihubmix:'AIHubMix',custom:'Custom API'}[apiMode] || apiMode),
      'API key: ' + (hasKey || byId('api_key').value.trim() ? 'present (not connection-tested)' : 'not configured'),
      'Active model: ' + currentModel,
      'Todoist sync: ' + (byId('todoist_enabled').checked ? 'enabled; confirm on the watch after saving' : 'off'),
      'Location context: ' + (byId('location_enabled').checked ? 'on' : 'off'),
      'Health context: ' + (byId('health_enabled').checked ? 'on' : 'off')
    ];
    values.forEach(function(value) { var li = document.createElement('li'); li.textContent = value; list.appendChild(li); });
  }
  function showStep(next, focus) {
    clearStep();
    index = Math.max(0, Math.min(steps.length - 1, next));
    var step = steps[index];
    byId('guide_title').textContent = step.title;
    byId('guide_help').textContent = step.help;
    byId('guide_requirement').textContent = step.kind === 'Optional' ? 'Optional · keep your current choices and continue, or adjust them here.' : step.kind;
    byId('guide_error').textContent = '';
    byId('guide_preferences').hidden = index !== 0;
    byId('guide_progress_text').textContent = 'GUIDE · ' + (index + 1) + ' / ' + steps.length;
    byId('guide_progress').max = steps.length - 1;
    byId('guide_progress').value = index;
    byId('guide_previous').disabled = index === 0;
    byId('guide_next').hidden = index === steps.length - 1;
    byId('guide_next').textContent = index === 0 ? 'Start setup' : 'Continue';
    byId('guide_review').hidden = step.kind !== 'Review';
    document.body.classList.toggle('guide-reviewing', step.kind === 'Review');
    if (step.kind === 'Review') review();
    if (step.anchor) {
      var section = sectionFor(step.anchor);
      section.classList.add('guide-current'); section.open = true;
      if (step.fields) {
        var keep = step.fields.map(function(id) { return topChild(byId(id), section); });
        Array.prototype.forEach.call(section.querySelector('.section-body').children, function(el) {
          if (keep.indexOf(el) < 0) el.classList.add('guide-field-hidden');
        });
      }
    }
    if (focus) { panel.scrollIntoView({block:'start'}); byId('guide_title').focus({preventScroll:true}); }
  }
  function start() {
    if (!active) previousOpen = sections.map(function(section) { return section.open; });
    active = true;
    shownAt = Date.now();
    // Only a timestamp is persisted, never form values or keys. The seven-day
    // clock starts when the guide is shown, not on every ordinary settings visit.
    try { window.localStorage.setItem(STORAGE_KEY, String(shownAt)); } catch (e) {}
    document.body.classList.add('guide-active');
    panel.hidden = false; byId('guide_navigation').hidden = false;
    showStep(0, true);
  }
  function exit() {
    clearStep(); active = false;
    document.body.classList.remove('guide-active','guide-reviewing');
    panel.hidden = true; byId('guide_navigation').hidden = true;
    sections.forEach(function(section, i) { section.open = previousOpen[i]; });
    byId('guide_open').focus();
  }
  function canContinue() {
    var step = steps[index];
    if (step.anchor === 'mode_openrouter' && apiMode === 'custom') {
      var url = byId('custom_api_url').value.trim();
      if (!/^https?:\/\/[^\s]+$/i.test(url)) return 'Enter a full http(s) chat completions URL for your Custom API.';
    }
    if (step.anchor === 'api_key' && !hasKey && !byId('api_key').value.trim()) return 'Add an API key to use AI, or Skip Guide and finish later.';
    if (step.anchor === 'model_input' && !modelList.length) return 'Add at least one model offered by your provider.';
    if (step.anchor === 'memory_markdown' && !validateMemoryEditor()) return 'Check the Memory.md format and size before continuing.';
    return '';
  }
  byId('guide_open').addEventListener('click', start);
  byId('guide_exit').addEventListener('click', exit);
  byId('guide_optout').addEventListener('change', function() {
    try { window.localStorage.setItem(OPTOUT_KEY, this.checked ? '1' : '0'); } catch (e) {}
  });
  byId('guide_previous').addEventListener('click', function() { showStep(index - 1, true); });
  byId('guide_next').addEventListener('click', function() {
    var error = canContinue();
    if (error) { byId('guide_error').textContent = error; return; }
    showStep(index + 1, true);
  });
  ['clear_all','delete_key','delete_tts_key'].forEach(function(id) { byId(id).classList.add('guide-destructive'); });
  byId('delete_todoist_token').parentNode.classList.add('guide-destructive');
  window.paperGuide = {
    shouldShow:shouldShow,
    revealField:function(id) {
      if (!active) return;
      for (var i = 0; i < steps.length; i++) if (steps[i].anchor === id) { showStep(i, true); return; }
    }
  };
  var lastShown = null, optedOut = false;
  try {
    lastShown = window.localStorage.getItem(STORAGE_KEY);
    optedOut = window.localStorage.getItem(OPTOUT_KEY) === '1';
  } catch (e) {}
  byId('guide_optout').checked = optedOut;
  // A returned connection-test result must remain visible, never covered by
  // an automatic first-run tour after the phone has reopened the page.
  if (!optedOut && !getParam('todoist_test_result') && shouldShow(lastShown, Date.now())) start();
})();
