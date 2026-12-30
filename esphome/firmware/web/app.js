// The flight display's device page, from Apollo Automation's Pulse firmware.
// The planes and settings come from the gameday component's own routes:
//   GET  /gameday/state           one JSON document with the flights and every setting
//   POST /gameday/set?key=value   change settings (flyradius=15mi, night=1, tz=3 ...)
//   POST /gameday/action?do=name  refresh, power_ok (clears the brownout cap),
//                                 arcade (starts Pulse Arcade; 409 busy|updating|unconfirmed)
// The ESPHome event stream (/events) still carries the entities that stay
// for Home Assistant (Power, Brightness, Firmware...).
// Bundled with the time zone list by scripts/build_web.py, which defines
// TZS = [[name, iana], ...].

(() => {
  "use strict";

  const $ = (sel, root = document) => root.querySelector(sel);
  const el = (tag, cls, text) => {
    const n = document.createElement(tag);
    if (cls) n.className = cls;
    if (text !== undefined) n.textContent = text;
    return n;
  };
  // A button whose state is a CSS class also says it to screen readers:
  // switches with aria-checked, the other on/off buttons with aria-pressed.
  const setOn = (n, on, attr) => {
    n.classList.toggle("on", on);
    n.setAttribute(attr, String(on));
  };

  // ESPHome's shell has no viewport, language or title
  if (!$('meta[name="viewport"]')) {
    const vp = el("meta");
    vp.name = "viewport";
    vp.content = "width=device-width, initial-scale=1";
    document.head.appendChild(vp);
  }
  document.documentElement.lang = "en";
  document.title = "Flight display";

  // The tab's icon, a white airplane on blue, drawn here at 64x64. The
  // shell's own icon link is empty, so it is replaced.
  let iconUrl = "";
  const drawIcon = () => {
    const c = el("canvas");
    c.width = c.height = 64;
    const g = c.getContext("2d");
    g.scale(2, 2);
    g.fillStyle = "#1769e0";
    g.beginPath();
    g.moveTo(7, 0);
    g.arcTo(32, 0, 32, 32, 7);
    g.arcTo(32, 32, 0, 32, 7);
    g.arcTo(0, 32, 0, 0, 7);
    g.arcTo(0, 0, 32, 0, 7);
    g.fill();
    g.translate(16, 16);
    g.rotate(Math.PI / 4);
    g.translate(-16, -16);
    g.fillStyle = "#fff";
    g.fill(new Path2D("M16 3c1.3 0 2.1 1.7 2.1 3.6v5.6L28 18.3V21l-9.9-2.9v5.3l3.2 2.5V28L16 26.5 10.7 28v-2.1l3.2-2.5v-5.3L4 21v-2.7l9.9-6.1V6.6C13.9 4.7 14.7 3 16 3z"));
    document.querySelectorAll('link[rel~="icon"]').forEach((n) => n.remove());
    const icon = el("link");
    icon.rel = "icon";
    icon.type = "image/png";
    icon.href = iconUrl = c.toDataURL("image/png");
    document.head.appendChild(icon);
  };
  try {
    drawIcon();
  } catch (_) {
    // no canvas: the page works the same without an icon
  }

  // Where the project lives. SITE_URL is the installer and changelog site,
  // the GitHub Pages address today (CONTRIBUTING.md's "Moving to a new
  // address" lists every place it is set); REPO is the GitHub repository.
  const SITE_URL = "https://apolloautomation.github.io/gameday-scoreboard-main";
  const REPO = "ApolloAutomation/gameday-scoreboard-main";


  // ---- state -----------------------------------------------------------
  const ents = {};       // id -> last event payload ({id, name, state, value, option...})
  const byName = {};     // name -> id
  let D = null;          // /gameday/state document as the device last sent it
  let S = null;          // D with the page's unconfirmed posts on top; every render reads this
  let connected = false;
  let downSince = 0;     // page clock when the panel stopped answering, 0 while it answers
  let restart = "";      // what the board says while a reboot or reset runs
  let stopped = false;   // reset into setup: the panel won't be back on this network

  // ---- DOM -------------------------------------------------------------
  document.body.innerHTML = `
  <div class="wrap">
    <header class="top">
      <div class="brand">
        <div class="mark"></div>
        <div><h1>Flight display<small id="devname">connecting</small></h1></div>
      </div>
      <div class="conn" id="conn" aria-live="polite"><i></i><span>offline</span></div>
    </header>

    <div class="updbar" id="updBar" role="status" hidden><span id="updText"></span><span class="updbtns" id="updBtns"><button class="btn primary" id="updInstall">Install</button><button class="btn" id="updLater">Later</button></span></div>

    <div class="gone" id="gone" hidden></div>

    <div class="guardbar" id="guard" role="status" hidden>
      <div class="cur"><div><div class="name" id="guardName"></div><div class="lg" id="guardText"></div></div></div>
      <button class="btn" id="guardClear" hidden>Clear</button>
    </div>

    <section class="card quick" id="quick" aria-labelledby="quickTitle">
      <h2 id="quickTitle">Quick settings</h2>
      <div id="quickCtls"></div>
    </section>

    <div class="grid">
      <div class="col">
      <details class="card" id="panelCard" open>
        <summary><h2>Panel</h2><span class="peek">Showing, clock size, night hours</span></summary>
        <div id="panelCtls"></div>
        <div id="sizeCtls" hidden>
          <div class="ctl"><label for="clocksize">Clock size<small id="clocksizeHelp">The time on the Clock page and during the night hours. Large makes it bigger where it fits.</small></label><select id="clocksize" aria-label="Clock size" aria-describedby="clocksizeHelp"><option value="0">Normal</option><option value="1">Large</option></select></div>
        </div>
        <div id="nightCtls" hidden>
          <div class="ctl"><label>Night hours<small>Dims the panel overnight and shows the clock in place of the planes.</small></label><button class="sw" data-set="night" aria-label="Night hours"></button></div>
          <div id="nightRows" hidden>
            <div class="ctl"><label for="nightstart">From</label><input type="time" id="nightstart" step="60"></div>
            <div class="ctl"><label for="nightend">To</label><input type="time" id="nightend" step="60"></div>
            <div class="ctl"><label for="nightbri">Night brightness<small>A Brightness change during the night hours lasts until they end.</small></label><input type="range" id="nightbri" min="1" max="255" step="1"><span class="val" id="nightbriVal" aria-hidden="true"></span></div>
          </div>
        </div>
      </details>
      <details class="card flightcard" id="flightCard" hidden>
        <summary><h2>Flight Tracker</h2><span class="peek sum" id="flightSum"></span></summary>
        <p class="hint">The planes in the sky near a spot you pick: the nearest one's flight, airline, route, type, height, speed and how far away it is, taking turns with a list of the nearest and any tail numbers you track. Choose Flights under Showing.</p>
        <div class="ctl"><label for="flightWhere">Home location<small>A town, a ZIP or postal code, or a latitude and longitude like 40.64, -73.78. The panel keeps the spot and asks the flight data for the planes in a box around it.</small></label></div>
        <div class="flightrow"><input id="flightWhere" autocomplete="off" placeholder="Town, ZIP or lat, lon" aria-label="Home location"><button class="btn" id="flightFind">Find</button></div>
        <div class="flightpicks" id="flightPicks" role="group" aria-label="Places found" hidden></div>
        <p class="formmsg" id="flightMsg" role="alert" hidden></p>
        <div class="ctl" id="flightHomeRow" hidden><label>Planes near<small id="flightHome"></small></label><button class="btn" id="flightClear">Clear</button></div>
        <div class="ctl" id="flightMarks" hidden><label>Radar map<small id="flightMarksSay"></small><small>Map landmarks from <a href="https://www.naturalearthdata.com" target="_blank" rel="noopener">Natural Earth</a> and <a href="https://www.geonames.org" target="_blank" rel="noopener">GeoNames</a> (<a href="https://creativecommons.org/licenses/by/4.0/" target="_blank" rel="noopener">CC BY 4.0</a>)</small></label><button class="btn" id="flightMarksGo">Add landmarks</button></div>
        <div class="ctl"><label for="flightRadius">Within<small>How far from home a plane can be.</small></label><select id="flightRadius"></select></div>
        <div class="ctl"><label for="flightRx">Your own receiver<small>Optional: an ADS-B receiver on your network, which the panel reads first. For tar1090 its address is enough, like 192.168.1.50. For PiAware or another receiver, give its aircraft.json address, like http://192.168.1.50/skyaware/data/aircraft.json.</small></label></div>
        <div class="flightrow"><input id="flightRx" autocomplete="off" spellcheck="false" placeholder="192.168.1.50" aria-label="Your own receiver"><button class="btn" id="flightRxSave">Save</button></div>
        <div class="ctl"><label for="flightCardSec">Nearest plane<small>How long its card stays up before the next view.</small></label><select id="flightCardSec"></select></div>
        <div class="ctl"><label for="flightListSec">Nearby list<small>How long the list of nearby planes stays up, or Off to skip it.</small></label><select id="flightListSec"></select></div>
        <div class="ctl"><label for="flightTrackSec">Each tracked plane<small>How long each tail number below stays up while it's in the air or taxiing.</small></label><select id="flightTrackSec"></select></div>
        <div class="ctl"><label for="flightQrSec">Settings page code<small>How long a QR code for this page stays up in each round, or Off to skip it.</small></label><select id="flightQrSec"></select></div>
        <div class="ctl"><label for="flightWxSec">Airport weather<small>The nearest airport's weather, shown when no planes are nearby. Pick a time to give it a turn in every round, even with planes nearby.</small></label><select id="flightWxSec"></select></div>
        <div class="ctl"><label for="flightTail">Always track<small>Up to 8 tail numbers, like N123AB, followed anywhere in the world. A plane shows only while its signal reaches <a href="https://adsb.fi" target="_blank" rel="noopener">adsb.fi</a>.</small></label></div>
        <div class="flightrow"><input id="flightTail" autocomplete="off" autocapitalize="characters" spellcheck="false" maxlength="12" placeholder="N123AB" aria-label="Tail number"><button class="btn" id="flightTailAdd">Add</button></div>
        <p class="formmsg" id="flightTailMsg" role="alert" hidden></p>
        <div id="flightTails"></div>
        <p class="hint" id="flightNow" role="status"></p>
        <figure class="flightphoto" id="flightPhoto" hidden><a id="flightPhotoLink" target="_blank" rel="noopener"><img id="flightPhotoImg" alt=""></a><figcaption><span id="flightPhotoOf"></span> <a id="flightPhotoBy" target="_blank" rel="noopener"></a></figcaption></figure>
      </details>
      <details class="card flightcard" id="followCard" hidden>
        <summary><h2>Followed flights</h2><span class="peek sum" id="followSum"></span></summary>
        <p class="hint">Flights of people you follow, shown with their name wherever they are in the world. Connect a Flighty calendar, add flights by number, or both.</p>
        <div class="ctl"><label id="linkLabel">Flighty calendar<small id="linkSay" role="status"></small></label><button class="btn" id="linkRead" type="button" hidden>Read now</button><button class="btn" id="linkOff" type="button" hidden>Disconnect</button></div>
        <div id="linkPeople"></div>
        <form id="linkForm">
          <div class="flightrow"><input id="linkUrl" autocomplete="off" autocapitalize="off" spellcheck="false" placeholder="https://script.google.com/macros/s/..." aria-label="Calendar script address"><button class="btn primary">Connect</button></div>
          <p class="formmsg" id="linkMsg" role="alert" hidden></p>
        </form>
        <form id="linkNameForm" hidden>
          <div class="ctl"><label for="linkName">Name to show<small>For calendar flights that don't say whose they are.</small></label></div>
          <div class="flightrow"><input id="linkName" autocomplete="off" maxlength="11"></div>
        </form>
        <p class="hint">Add a flight by its number:</p>
        <div id="followPeople"></div>
        <form id="followForm">
          <div class="flightrow"><input id="followName" autocomplete="off" maxlength="11" placeholder="Name, like Alex" aria-label="Name on the display"><input id="followFlight" autocomplete="off" autocapitalize="characters" spellcheck="false" maxlength="9" placeholder="Flight, like DL1234" aria-label="Flight number"></div>
          <div class="ctl"><label for="followDep">Departs<small>Optional, in this device's time zone. Without it, the flight shows whenever that number is in the air.</small></label></div>
          <div class="flightrow"><input type="datetime-local" id="followDep"></div>
          <div class="ctl"><label for="followArr">Arrives<small>Optional. With it, the display can say how early or late the flight is.</small></label></div>
          <div class="flightrow"><input type="datetime-local" id="followArr"></div>
          <p class="formmsg" id="followMsg" role="alert" hidden></p>
          <button class="btn primary" id="followAdd">Add flight</button>
        </form>
        <p class="hint" style="margin-top:10px">Regional flights are looked for under the partner's code too. If one never appears, add it by that code, like SKW5123 in place of DL5123.</p>
        <div class="ctl"><label for="followStart">Start showing<small>Before the departure time.</small></label><select id="followStart"><option value="0">At departure</option><option value="1">1 hour before</option><option value="2">2 hours before</option><option value="4">4 hours before</option></select></div>
        <div class="ctl"><label for="followKeep">Keep showing<small>After it lands.</small></label><select id="followKeep"><option value="0">Not at all</option><option value="15">15 minutes</option><option value="30">30 minutes</option><option value="60">1 hour</option><option value="120">2 hours</option></select></div>
        <div class="ctl"><label for="followStay">While in the air<small>Stay on followed flights, or take turns with nearby planes.</small></label><select id="followStay"><option value="1">Stay on them</option><option value="0">Take turns</option></select></div>
        <div class="ctl"><label for="followSec">Each view<small>How long each followed flight stays up. With two or more in the air, a list of them takes a turn too.</small></label><select id="followSec"></select></div>
        <div class="ctl"><label for="followSpeed">Speed<small>For followed flights only.</small></label><select id="followSpeed"><option value="auto">Same as nearby planes</option><option value="mph">mph</option><option value="kt">knots</option><option value="kmh">km/h</option></select></div>
        <div class="ctl"><label>Sample flights<small id="followSampleSay">Shows every screen on the display with made-up flights, for about a minute.</small></label><button class="btn" id="followSample">Show samples</button></div>
      </details>
      </div>
      <div class="col">
      <details class="card" id="setupCard">
        <summary><h2>Setup</h2><span class="peek">Timezone, startup, matrix</span></summary>
        <p class="hint">Things you set once.</p>
        <div class="sub">Time</div>
        <div class="tzline" id="tzline">Timezone not known yet</div>
        <div class="ctl" id="tzpick" hidden><label for="tzsel">Timezone</label><select id="tzsel"></select></div>
        <div class="sub">Startup</div>
        <div class="ctl">
          <label>Show the address when the panel starts<small>After every restart: the panel's IP address and a QR code that opens this page, for about 15 seconds. Your router can change the address, and this is where you'll see the new one. Hold the button about 2 seconds to see it again any time.</small></label>
          <button class="sw" data-set="bootaddr" aria-label="Show the address when the panel starts"></button>
        </div>
        <div class="sub">Matrix</div>
        <p class="hint">Click the picture that matches yours. The panel restarts with the new layout.</p>
        <div class="panels" id="panels">
          <button class="panelpick" data-cols="1" aria-label="One 64x64 panel">
            <svg viewBox="0 0 96 48" aria-hidden="true"><rect x="30" y="6" width="36" height="36" rx="3"/></svg>
            <span>One 64x64 panel</span>
          </button>
          <button class="panelpick" data-cols="2" aria-label="One 128x64 panel, or two 64x64 side by side">
            <svg viewBox="0 0 96 48" aria-hidden="true"><rect x="10" y="6" width="36" height="36" rx="3"/><rect x="50" y="6" width="36" height="36" rx="3"/></svg>
            <span>One 128x64 panel</span>
            <small>or two 64x64 side by side</small>
          </button>
          <button class="panelpick" data-cols="3" aria-label="Three 64x64 panels side by side">
            <svg viewBox="0 0 96 48" aria-hidden="true"><rect x="5" y="11" width="26" height="26" rx="2"/><rect x="35" y="11" width="26" height="26" rx="2"/><rect x="65" y="11" width="26" height="26" rx="2"/></svg>
            <span>Three wide</span>
            <small>three 64x64 side by side</small>
          </button>
          <button class="panelpick" data-cols="4" aria-label="Four 64x64 panels side by side">
            <svg viewBox="0 0 96 48" aria-hidden="true"><rect x="2" y="14" width="20" height="20" rx="2"/><rect x="26" y="14" width="20" height="20" rx="2"/><rect x="50" y="14" width="20" height="20" rx="2"/><rect x="74" y="14" width="20" height="20" rx="2"/></svg>
            <span>Four wide</span>
            <small>four 64x64 side by side</small>
          </button>
          <button class="panelpick" data-cols="2x2" aria-label="Four 64x64 panels in two rows of two">
            <svg viewBox="0 0 96 48" aria-hidden="true"><rect x="27" y="2" width="20" height="20" rx="2"/><rect x="49" y="2" width="20" height="20" rx="2"/><rect x="27" y="26" width="20" height="20" rx="2"/><rect x="49" y="26" width="20" height="20" rx="2"/></svg>
            <span>Two rows of two</span>
            <small>four 64x64, 128x128</small>
          </button>
        </div>
        <div class="ctl" id="wiringRow" hidden>
          <label for="wiringSel">How the rows are mounted<small>The panel with the controller and the one it feeds are the top row. If part of the board shows upside down, try another choice.</small></label>
          <select id="wiringSel">
            <option value="0">Bottom row upside down</option>
            <option value="2">Top row upside down</option>
            <option value="1">All upright</option>
          </select>
        </div>
        <p class="hint">With three or four panels, set up Wi-Fi through the panel's hotspot: Bluetooth setup is off to leave memory for the panels. Use a 5 V supply rated for all of them.</p>
      </details>
      <details class="card" id="deviceCard">
        <summary><h2>Device</h2><span class="peek" id="devicePeek">Updates, Wi-Fi, diagnostics</span></summary>
        <div class="actions" id="actions"></div>
        <div class="fw" id="fw" hidden>
          <div class="fwline"><span id="fwText">Firmware</span><button class="btn primary" id="fwInstall" hidden>Install</button></div>
          <div class="fwsub" id="fwSub"></div>
        </div>
        <div class="ctl" id="autoupdRow" hidden>
          <label>Install updates automatically<small>Between 3 and 5 AM. Off: this page tells you when an update is out.</small></label>
          <button class="sw" data-set="autoupd" aria-label="Install updates automatically"></button>
        </div>
        <div class="ctl" id="betaRow" hidden>
          <label>Follow beta<small>Get test versions of the next release before everyone else. They can have bugs. Turned off, the panel stays on its beta until the next release.</small></label>
          <button class="sw" data-set="beta" aria-label="Follow beta"></button>
        </div>
        <div id="netsCard" hidden>
          <div class="sub">Wi-Fi networks</div>
          <p class="hint">When it starts, the panel tries these from the top and joins the first one that works. It stays on that one until it loses it or restarts.</p>
          <div id="nets"></div>
          <p class="hint" id="netsEmpty" hidden>No saved networks.</p>
          <form id="netForm" autocomplete="off">
            <div class="ctl"><label for="netName">Add a network<small id="netRoom"></small></label></div>
            <div class="flightrow"><input id="netName" autocomplete="off" autocapitalize="none" autocorrect="off" spellcheck="false" placeholder="Wi-Fi name" aria-label="Wi-Fi name"></div>
            <div class="flightrow"><input id="netPass" type="password" autocomplete="new-password" autocapitalize="none" autocorrect="off" spellcheck="false" placeholder="Password" aria-label="Wi-Fi password"><button type="button" class="btn" id="netShow" aria-pressed="false">Show</button><button class="btn primary" id="netAdd">Add</button></div>
            <p class="formmsg" id="netMsg" role="alert" hidden></p>
          </form>
        </div>
        <div class="ctl" style="margin-top:8px"><label>Address<small>Your router can give the panel a new address, usually after a power cut or a router restart. The panel shows its address each time it starts, and again when you hold its button for about 2 seconds. To keep it the same, reserve it in your router's settings.</small></label><span class="val" id="ip"></span></div>
        <div class="ctl"><label>Name</label><span class="val" id="hostname"></span></div>
        <div class="sub">Diagnostics</div>
        <div class="ctl"><label>Color test<small>Shows red, green and blue on the panel for a minute, each with its name under it, to check that the colors are right.</small></label><button class="btn" id="colorTest">Show</button></div>
        <div id="health" hidden>
          <div class="ctl"><label>Last restart<small id="hBoots"></small></label><span class="val" id="hStart"></span></div>
          <div class="ctl"><label>Trouble since power on<small>Crashes, freezes and power dips</small></label><span class="val" id="hFault"></span></div>
          <div class="ctl"><label>Free memory</label><span class="val" id="hHeap"></span></div>
          <div class="ctl" id="hTempRow" hidden><label>Chip temperature<small>Above 75 C the panel dims until it cools</small></label><span class="val" id="hTemp"></span></div>
          <div class="ctl" id="hPowerRow" hidden><label>Power dips<small>Brownout restarts since the panel was made</small></label><span class="val" id="hPower"></span></div>
          <div class="ctl"><label>Last flight read</label><span class="val" id="hFlights"></span></div>
          <div class="ctl"><label>Firmware</label><span class="val" id="hFw"></span></div>
        </div>
        <div class="ctl"><label>Signal</label><span class="val" id="rssi"></span></div>
        <div id="wifiDiag" hidden>
          <p class="weak" id="wifiWeak" role="status" hidden>Weak signal. Move the panel closer to the router, or the router closer to the panel.</p>
          <div class="spark" id="wifiSparkBox" hidden>
            <svg id="wifiSpark" viewBox="0 0 288 48" preserveAspectRatio="none" role="img"></svg>
            <div class="sparklbl"><span id="wifiFrom"></span><span>Dashed: weak below -75 dBm</span><span>Now</span></div>
          </div>
          <div class="ctl"><label>Wi-Fi drops<small id="wifiLast"></small></label><span class="val" id="wifiDrops"></span></div>
        </div>
        <div class="ctl"><label>Free PSRAM</label><span class="val" id="psram"></span></div>
        <div class="ctl"><label>Data used<small>Everything the panel has downloaded since it started</small></label><span class="val" id="dataUsed"></span></div>
        <div id="arcadeRow" hidden>
          <div class="sub">Pulse Arcade</div>
          <div class="ctl"><label>Can it run DOOM?<small>Starts Pulse Arcade, the Doom engine with the free Freedoom game, played with an Xbox controller. The panel leaves Apollo Pulse while it runs.</small></label><button class="btn" id="arcadeGo">Start</button></div>
        </div>
        <div class="sub">Restart and reset</div>
        <div class="actions" id="dangerActions"></div>
      </details>
      </div>
    </div>

    <p class="foot">
      <span id="ver"></span><span>·</span>
      <a href="${SITE_URL}/docs/" target="_blank" rel="noopener">Help</a><span>·</span>
      <a href="https://github.com/${REPO}" target="_blank" rel="noopener">Source code</a>
      <span>·</span><span>flight data from adsb.fi, adsb.lol and adsbdb</span>
    </p>
  </div>

  <div class="toast" id="toast" role="status"></div>`;

  // The airplane in the header
  const mark = document.querySelector(".brand .mark");

  if (iconUrl) mark.style.background = "url(" + iconUrl + ") center / cover";

  // ---- cards that fold ---------------------------------------------------
  // localStorage "gd.expand" opens every card, for tests
  let folds = {};
  let expandAll = false;
  try {
    const v = JSON.parse(localStorage.getItem("gd.cards"));
    if (v && typeof v === "object") folds = v;
    expandAll = localStorage.getItem("gd.expand") === "1";
  } catch (_) {}
  const folded = (id) => (expandAll ? true : folds[id]);
  document.querySelectorAll("details.card").forEach((d) => {
    if (typeof folded(d.id) === "boolean") d.open = folded(d.id);
    // Fires before the toggle, so d.open is the old state
    d.firstElementChild.addEventListener("click", () => {
      folds[d.id] = !d.open;
      try { localStorage.setItem("gd.cards", JSON.stringify(folds)); } catch (_) {}
    });
  });
  const openUnlessChosen = (id) => { if (typeof folded(id) !== "boolean") $("#" + id).open = true; };

  // ---- helpers ---------------------------------------------------------
  let toastTimer;
  const toast = (t) => {
    const n = $("#toast");
    n.textContent = t;
    n.classList.add("on");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => n.classList.remove("on"), 1800);
  };

  // Entity ids come as "domain/Name" (ESPHome 2026.x) or "domain-object_id"
  // (older builds). Control URLs are /{domain}/{entity name}/{action}, matched
  // against the entity's name, so the name is what goes in the URL.
  const domainOf = (e) => e.domain || String(e.id || "").split(/[\/-]/)[0];
  const post = async (id, action, params, attempt = 0) => {
    const e = ents[id] || { id };
    const domain = domainOf(e);
    const target = e.name || String(id).split("/")[1] || String(id).split("-").slice(1).join("-");
    const qs = params
      ? "?" + Object.entries(params).map(([k, v]) => k + "=" + encodeURIComponent(v)).join("&")
      : "";
    try {
      const r = await fetch(`/${domain}/${encodeURIComponent(target)}/${action}${qs}`, { method: "POST" });
      if (!r.ok) throw new Error("HTTP " + r.status);
      return true;
    } catch (e) {
      if (attempt < 1) {
        // The device only has a handful of sockets; a busy moment is normal.
        await new Promise((res) => setTimeout(res, 500));
        return post(id, action, params, attempt + 1);
      }
      toast("Device did not respond (" + (e.message || "network") + "). Try again.");
      return false;
    }
  };

  // ---- gameday routes ----------------------------------------------------
  const qs = (params) => Object.entries(params).map(([k, v]) => k + "=" + encodeURIComponent(v)).join("&");
  // A tap redraws from what it posted, not from the device's last answer: a
  // state read that left before the device applied the post still carries
  // the old value. Each posted setting is held here until a read shows it,
  // or a read that left after the device answered the post (APPLY_MS for
  // its main loop to apply it) comes back. Then the device's value wins.
  const APPLY_MS = 300;
  const held = {};       // key -> {v: the value as the state document has it, ack: when the post was answered}
  const stateForm = {
    clocksize: Number, bootaddr: (v) => v === "1", autoupd: (v) => v === "1", beta: (v) => v === "1",
    night: (v) => v === "1", nightstart: String, nightend: String, nightbri: Number,
    flyhome: String, flyplace: String, flyradius: String, flyreceiver: String, flytails: String,
    flycardsec: Number, flylistsec: Number, flytracksec: Number, flyqrsec: Number, flywxsec: Number,
    flyfollow: String, flyfolstart: Number, flyfolkeep: Number, flyfolstay: Number, flyfolsec: Number, flyfolspeed: String,
    flyfolsample: (v) => v === "1", flylinkname: String,
  };
  const overlay = () => {
    if (!D) return;
    S = Object.assign({}, D);
    for (const k of Object.keys(held)) S[k] = held[k].v;
  };

  let stateTimer = null;
  let stateInflight = false;
  let stateAgain = false;
  const fetchState = async () => {
    if (stopped) return;
    // A read asked for during another one runs after it, so it sees the latest post.
    if (stateInflight) { stateAgain = true; return; }
    stateInflight = true;
    const left = Date.now();
    // A panel that lost power never closes the connection, so give up on it.
    const ctl = new AbortController();
    const timer = setTimeout(() => ctl.abort(), 8000);
    let reached = false;
    try {
      const r = await fetch("/gameday/state?_=" + left, { cache: "no-store", signal: ctl.signal });
      reached = true;
      streamCheck(downSince);
      answered();
      if (r.ok) {
        D = await r.json();
        for (const k of Object.keys(held)) {
          const h = held[k];
          if (h.ack && (D[k] === h.v || left > h.ack + APPLY_MS)) delete held[k];
        }
        overlay();
        renderAll();
        if (Object.values(held).some((h) => h.ack)) scheduleState(APPLY_MS + 100);
      }
    } catch (_) {
      // The poll comes back around.
      if (!reached) unanswered();
    }
    clearTimeout(timer);
    stateInflight = false;
    if (stateAgain) { stateAgain = false; fetchState(); }
  };
  const scheduleState = (ms) => { clearTimeout(stateTimer); stateTimer = setTimeout(fetchState, ms); };
  const postSet = async (params, attempt = 0) => {
    try {
      const r = await fetch("/gameday/set?" + qs(params), { method: "POST" });
      if (!r.ok) throw new Error("HTTP " + r.status);
      return true;
    } catch (e) {
      if (attempt < 1) {
        await new Promise((res) => setTimeout(res, 500));
        return postSet(params, attempt + 1);
      }
      toast("Device did not respond (" + (e.message || "network") + "). Try again.");
      return false;
    }
  };
  // Settings post. Posts go one at a time, in tap order, so a slow one (or its
  // retry) never lands after a later one. The device applies them on its main
  // loop, so re-read shortly after.
  let setQueue = Promise.resolve();
  const setGD = (params) => {
    const mine = {};
    for (const k of Object.keys(params)) {
      if (!stateForm[k]) continue;
      mine[k] = held[k] = { v: stateForm[k](String(params[k])), ack: 0 };
    }
    if (Object.keys(mine).length) { overlay(); renderAll(); }
    const run = setQueue.then(() => postSet(params)).then((ok) => {
      for (const k of Object.keys(mine)) {
        if (held[k] !== mine[k]) continue;  // a later tap posted this key again
        if (ok) held[k].ack = Date.now();
        else delete held[k];
      }
      if (!ok) { overlay(); renderAll(); }
      scheduleState(APPLY_MS + 100);
      return ok;
    });
    setQueue = run;
    return run;
  };
  const doAction = async (name) => {
    try {
      const r = await fetch("/gameday/action?do=" + name, { method: "POST" });
      if (!r.ok) throw new Error("HTTP " + r.status);
      return true;
    } catch (e) {
      toast("Device did not respond (" + (e.message || "network") + ")");
      return false;
    }
  };

  // Every ping calls this; #conn is a live region, so only a flip touches it.
  const setConn = (on) => {
    if (on === connected) return;
    connected = on;
    const c = $("#conn");
    c.classList.toggle("on", on);
    c.querySelector("span").textContent = on ? "live" : "offline";
  };

  // The panel's own miss count can't say it has gone, so the page keeps its
  // own: a state read that gets no answer while the stream is down, or two in
  // a row while the stream still looks open (a panel that lost power).
  let readFails = 0;
  let firstFailAt = 0;
  const renderGone = () => {
    const line = $("#gone");
    line.textContent = restart
      || (downSince ? "Panel not answering since " + new Date(downSince).toLocaleTimeString([], { hour: "numeric", minute: "2-digit" }) : "");
    if (!line.textContent && S && S.captive) line.textContent = "The panel's Wi-Fi needs a sign-in";
    line.hidden = !line.textContent;
  };
  const answered = () => {
    readFails = 0;
    if (downSince) { downSince = 0; renderGone(); }
  };
  const unanswered = () => {
    if (!readFails++) firstFailAt = Date.now();
    if (downSince || (connected && readFails < 2)) return;
    downSince = firstFailAt;
    setConn(false);
    renderGone();
  };

  // ---- board rendering ---------------------------------------------------
  // ---- night hours and the static controls --------------------------------
  const nightBri = $("#nightbri");
  nightBri.oninput = () => ($("#nightbriVal").textContent = nightBri.value);
  nightBri.onchange = () => setGD({ nightbri: nightBri.value });
  // Cleared time fields give ""; don't post those
  ["nightstart", "nightend"].forEach((key) => {
    const input = $("#" + key);
    input.onchange = () => { if (/^\d\d:\d\d$/.test(input.value)) setGD({ [key]: input.value }); };
  });
  // What lights a dark panel, by main display
  const clockSize = $("#clocksize");
  clockSize.onchange = () => setGD({ clocksize: clockSize.value });
  document.querySelectorAll(".sw[data-set]").forEach((sw) => {
    sw.setAttribute("role", "switch");
    setOn(sw, false, "aria-checked");
    sw.onclick = () => setGD({ [sw.dataset.set]: S && S[sw.dataset.set] ? 0 : 1 });
  });
  // The words beside a switch flip it too
  document.addEventListener("click", (ev) => {
    const lab = ev.target.closest(".ctl > label:not([for])");
    if (!lab || ev.target.closest("a, button, input, select")) return;
    const sws = lab.parentElement.querySelectorAll(":scope > .sw");
    if (sws.length === 1 && !sws[0].disabled) sws[0].click();
  });
  const renderSettings = () => {
    if (!S) return;
    document.querySelectorAll(".sw[data-set]").forEach((sw) => setOn(sw, !!S[sw.dataset.set], "aria-checked"));
    $("#sizeCtls").hidden = S.clocksize === undefined;
    if (document.activeElement !== clockSize) clockSize.value = String(S.clocksize || 0);
    $("#nightCtls").hidden = S.night === undefined;
    $("#nightRows").hidden = !S.night;
    for (const key of ["nightstart", "nightend"])
      if (document.activeElement !== $("#" + key)) $("#" + key).value = S[key] || "";
    if (document.activeElement !== nightBri) {
      nightBri.value = S.nightbri || 1;
      $("#nightbriVal").textContent = String(S.nightbri || 1);
    }
    // A build that can't install updates, or has no beta to follow, leaves these out
    $("#autoupdRow").hidden = S.autoupd === undefined;
    $("#betaRow").hidden = S.beta === undefined;
    renderArcade();
    // The firmware box's rollback line and overnight note read this document,
    // which can land after the update entity does. A check in progress keeps
    // saying so; its answer redraws the box.
    if (!fwChecking && fwInputs() !== fwDrawn && ents[byName["Firmware"]]) renderUpdate(ents[byName["Firmware"]]);
  };

  // ---- panel picker ------------------------------------------------------------
  // rows 2 means the 2x2; older firmware omits rows, wiring
  const PANEL_SIZES = { 1: "64x64", 2: "128x64", 3: "192x64", 4: "256x64", "2x2": "128x128" };
  const restartAs = (as) => {
    toast(as);
    waitForReboot("", as + ". This page reconnects when the panel is back.");
    toBoard();
  };
  const renderPanels = () => {
    if (!S || !S.panels) return;
    const cur = (S.rows || 1) > 1 ? S.panels + "x" + S.rows : String(S.panels);
    const picks = document.querySelectorAll("#panels .panelpick");
    const sel = $("#wiringSel");
    picks.forEach((b) => {
      setOn(b, b.dataset.cols === cur, "aria-pressed");
      b.onclick = async () => {
        if (b.dataset.cols === cur) return;
        const size = PANEL_SIZES[b.dataset.cols];
        if (!confirm("Restart the panel as " + size + "?")) return;
        picks.forEach((x) => (x.disabled = true));
        // Keep the saved wiring; change it after the restart
        const params = { panels: b.dataset.cols };
        if (b.dataset.cols === "2x2") params.wiring = String(S.wiring || 0);
        // Only a layout the panel took restarts it; a failed post has said so.
        if (!(await setGD(params))) {
          picks.forEach((x) => (x.disabled = false));
          return;
        }
        restartAs("Restarting as " + size);
      };
    });
    // Wiring matters on the 2x2 only
    $("#wiringRow").hidden = cur !== "2x2" || S.wiring === undefined;
    if (document.activeElement !== sel) sel.value = String(S.wiring || 0);
    sel.onchange = async () => {
      const was = String(S.wiring || 0);
      if (!confirm("Restart the panel with the new wiring?")) {
        sel.value = was;
        return;
      }
      sel.disabled = true;
      const ok = await setGD({ wiring: sel.value });
      sel.disabled = false;
      if (!ok) {
        sel.value = was;
        return;
      }
      restartAs("Restarting with the new wiring");
    };
  };

  // ---- Pulse Arcade ------------------------------------------------------
  // "arcade": arcade builds only, 1 while starting
  let arcadeGoing = false;
  const renderArcade = () => {
    $("#arcadeRow").hidden = !S || S.arcade === undefined;
    const busy = arcadeGoing || (!!S && S.arcade === 1);
    const b = $("#arcadeGo");
    b.disabled = busy;
    b.textContent = busy ? "Starting" : "Start";
  };
  const arcadeAsk = (ip) => "Start Pulse Arcade?\n\n"
    + "The panel leaves Apollo Pulse, and this page stops working until you hold View or Share on the Xbox controller for 2 seconds, or unplug the panel and plug it back in.\n\n"
    + "The first start downloads about 5 MB and can take a minute.\n\n"
    + (ip ? "Note the panel's address first: " + ip + ". " : "Note the panel's IP address first. ")
    + "Its .local name doesn't work while the arcade runs.";
  const ARCADE_NO = {
    busy: "The arcade is already starting",
    updating: "Not now: a Pulse update is installing. Try again in a few minutes.",
    unconfirmed: "Not now: Pulse just updated. Try again in a few minutes.",
  };
  // Waits for the panel to leave, then to come back
  const arcadeWatch = (ip) => {
    let sawDown = false;
    stopped = true;
    closeStream();
    showRestart("Starting the arcade. The first start downloads about 5 MB and can take a minute, then the panel restarts into it.");
    toBoard();
    const tick = async () => {
      const ctl = new AbortController();
      const timer = setTimeout(() => ctl.abort(), 3000);
      let st = null;
      try {
        const r = await fetch("/gameday/state?_=" + Date.now(), { cache: "no-store", signal: ctl.signal });
        if (r.ok) st = await r.json();
      } catch (_) {}
      clearTimeout(timer);
      if (st && sawDown) { location.reload(); return; }
      if (!st && !sawDown) {
        sawDown = true;
        showRestart("The panel is running the arcade, so this page can't reach it. Hold View or Share on the controller for 2 seconds to go back to Apollo Pulse"
          + (ip ? ", or open http://" + ip + "/arcade/back" : "") + ". This page comes back with Pulse.");
      }
      // Still on Pulse and not starting: the download failed
      if (st && !st.arcade) {
        arcadeGoing = false;
        stopped = false;
        restart = "";
        renderGone();
        renderArcade();
        toast("The arcade didn't start, so Pulse kept running. Check the panel's internet and try again.");
        connect();
        fetchState();
        return;
      }
      setTimeout(tick, sawDown ? 5000 : 2000);
    };
    setTimeout(tick, 2000);
  };
  $("#arcadeGo").onclick = async () => {
    if (arcadeGoing || (S && S.arcade === 1)) return;
    const ip = $("#ip").textContent.trim();
    if (!confirm(arcadeAsk(ip))) return;
    arcadeGoing = true;
    renderArcade();
    let r = null;
    try { r = await fetch("/gameday/action?do=arcade", { method: "POST" }); } catch (_) {}
    if (r && r.ok) { arcadeWatch(ip); return; }
    let why = "";
    try { if (r && r.status === 409) why = (await r.json()).error; } catch (_) {}
    // Another start is running: follow it
    if (why === "busy") { toast(ARCADE_NO.busy); arcadeWatch(ip); return; }
    arcadeGoing = false;
    renderArcade();
    toast(ARCADE_NO[why] || "Device did not respond (" + (r ? "HTTP " + r.status : "network") + ")");
  };

  // ---- controls --------------------------------------------------------
  const controlDefs = [
    { name: "Power", into: "#quickCtls", label: "Panel on" },
    { name: "Brightness", into: "#quickCtls", label: "Brightness" },
    { name: "Select Page", into: "#panelCtls", label: "Showing" },
    { name: "Check for Updates", into: "#actions", label: "Check for updates" },
    // restart: "" waits for the panel to come back; otherwise the panel
    // restarts into setup and this says why.
    { name: "Reboot", into: "#dangerActions", label: "Reboot", danger: true, restart: "" },
    { name: "Reset Wi-Fi", into: "#dangerActions", label: "Reset Wi-Fi", danger: true,
      restart: "The panel is restarting into Wi-Fi setup for 15 minutes, so this page won't reconnect. Its settings are kept, and unplugging it and plugging it back in takes it back to the Wi-Fi it already knows." },
    { name: "Factory Reset", into: "#dangerActions", label: "Factory reset", danger: true,
      restart: "The panel is restarting into setup with everything erased, so this page won't reconnect." },
  ];
  const built = {};
  const buildControl = (def, e) => {
    const domain = domainOf(e);
    const host = $(def.into);
    if (domain === "button") {
      const b = el("button", "btn" + (def.danger ? " danger" : ""), def.label);
      b.onclick = async () => {
        if (def.danger && !confirm(def.label + "?")) return;
        const sent = post(e.id, "press");
        if (def.name === "Check for Updates") { checkForUpdates(b); return; }
        toast(def.label);
        if (def.restart === undefined || !(await sent)) return;
        if (def.restart === "") waitForReboot("", "Restarting. This page reconnects when the panel is back.");
        else intoSetup(def.restart);
        toBoard();
      };
      host.appendChild(b);
      return { update() {} };
    }
    const row = el("div", "ctl");
    const label = el("label", null, def.label);
    const id = "ctl-" + def.name.toLowerCase().replace(/[^a-z0-9]+/g, "-");
    row.appendChild(label);
    if (domain === "switch") {
      const sw = el("button", "sw");
      sw.setAttribute("role", "switch");
      sw.setAttribute("aria-label", def.label);
      setOn(sw, false, "aria-checked");
      sw.onclick = () => {
        const on = !sw.classList.contains("on");
        setOn(sw, on, "aria-checked");
        post(e.id, on ? "turn_on" : "turn_off");
      };
      row.appendChild(sw);
      host.appendChild(row);
      return { update(ev) { setOn(sw, ev.value === true || ev.state === "ON", "aria-checked"); } };
    }
    if (domain === "number") {
      const val = el("span", "val");
      val.setAttribute("aria-hidden", "true");
      const r = el("input");
      r.id = label.htmlFor = id;
      r.type = "range";
      r.min = e.min_value ?? 0;
      r.max = e.max_value ?? 100;
      r.step = e.step ?? 1;
      r.oninput = () => (val.textContent = r.value);
      r.onchange = () => post(e.id, "set", { value: r.value });
      row.appendChild(r);
      row.appendChild(val);
      host.appendChild(row);
      return { update(ev) { if (document.activeElement !== r) { r.value = ev.value; val.textContent = ev.value; } } };
    }
    if (domain === "select") {
      const s = el("select");
      s.id = label.htmlFor = id;
      (e.option || []).forEach((o) => s.appendChild(el("option", null, o)));
      s.onchange = () => post(e.id, "set", { option: s.value });
      row.appendChild(s);
      host.appendChild(row);
      return { update(ev) { if (ev.option) { s.innerHTML = ""; ev.option.forEach((o) => s.appendChild(el("option", null, o))); } s.value = ev.value; } };
    }
    return { update() {} };
  };
  // ---- timezone suggestion from the browser --------------------------------
  // Browsers report an IANA zone; the device's list carries one IANA name per
  // entry plus a few common aliases here. Same-zone cities all map to the
  // same POSIX rule, so a near match is still the right choice.
  const TZ_ALIASES = {
    "America/Detroit": "America/New_York", "America/Indiana/Indianapolis": "America/New_York",
    "America/Kentucky/Louisville": "America/New_York", "America/Nassau": "America/New_York",
    "America/Indiana/Knox": "America/Chicago", "America/Menominee": "America/Chicago",
    "America/North_Dakota/Center": "America/Chicago", "America/Matamoros": "America/Chicago", "America/Ojinaga": "America/Chicago",
    "America/Boise": "America/Denver", "America/Ciudad_Juarez": "America/Denver", "America/Tijuana": "America/Los_Angeles",
    "America/Juneau": "America/Anchorage", "America/Sitka": "America/Anchorage", "America/Nome": "America/Anchorage",
    "America/Montreal": "America/Toronto", "America/Nipigon": "America/Toronto", "America/Thunder_Bay": "America/Toronto",
    "America/Iqaluit": "America/Toronto", "America/Rainy_River": "America/Winnipeg", "America/Yellowknife": "America/Edmonton",
    "America/Inuvik": "America/Edmonton", "America/Dawson_Creek": "America/Vancouver", "America/Fort_Nelson": "America/Vancouver",
    "America/Creston": "America/Vancouver", "America/Whitehorse": "America/Vancouver", "America/Dawson": "America/Vancouver",
    "America/Regina": "America/Edmonton", "America/Swift_Current": "America/Edmonton", "America/Atikokan": "America/Winnipeg",
    "America/Coral_Harbour": "America/Winnipeg", "America/Moncton": "America/Halifax", "America/Glace_Bay": "America/Halifax",
    "America/Goose_Bay": "America/Halifax",
    "Europe/Dublin": "Europe/London", "Europe/Paris": "Europe/Berlin", "Europe/Madrid": "Europe/Berlin", "Europe/Rome": "Europe/Berlin",
    "Europe/Amsterdam": "Europe/Berlin", "Europe/Brussels": "Europe/Berlin", "Europe/Vienna": "Europe/Berlin", "Europe/Zurich": "Europe/Berlin",
    "Europe/Stockholm": "Europe/Berlin", "Europe/Oslo": "Europe/Berlin", "Europe/Copenhagen": "Europe/Berlin", "Europe/Warsaw": "Europe/Berlin",
    "Europe/Prague": "Europe/Berlin", "Europe/Budapest": "Europe/Berlin",
    "Australia/Melbourne": "Australia/Sydney", "Australia/Hobart": "Australia/Sydney", "Australia/Canberra": "Australia/Sydney",
  };
  const browserZoneName = () => {
    let iana = "";
    try { iana = Intl.DateTimeFormat().resolvedOptions().timeZone || ""; } catch (_) {}
    if (!iana) return null;
    const target = TZ_ALIASES[iana] || iana;
    const hit = TZS.find((z) => z[1] === target);
    return hit ? hit[0] : null;
  };
  // The panel follows the browser's zone unless someone picked one by hand.
  // The Time card is a single line; the dropdown only appears on request.
  let tzApplied = false;
  const tzsel = $("#tzsel");
  TZS.forEach((z, i) => { const o = el("option", null, z[0]); o.value = String(i); tzsel.appendChild(o); });
  tzsel.onchange = () => { setGD({ tzauto: 0, tz: tzsel.value }); $("#tzpick").hidden = true; };
  // The line's parts are made once and only their words change, so a redraw
  // never takes the keyboard focus off the button. A button, not a bare
  // link, so the keyboard and screen readers reach it.
  const tzName = el("b");
  const tzHow = el("span", "muted");
  const tzLink = el("button", "lnk");
  const renderTime = () => {
    if (!S) return;
    if (!tzName.isConnected) $("#tzline").replaceChildren(tzName, tzHow, tzLink);
    const cur = S.tz_name || "";
    const auto = !!S.tz_auto;
    const mine = browserZoneName();
    const mineIdx = mine ? TZS.findIndex((z) => z[0] === mine) : -1;
    const pick = $("#tzpick");
    if (document.activeElement !== tzsel) tzsel.value = String(S.tz);
    tzName.textContent = cur || "Not set";
    if (auto) {
      tzHow.textContent = mine ? " · set from this browser" : " · this browser's zone is not in the list";
      tzLink.textContent = "choose manually";
      tzLink.onclick = () => { pick.hidden = !pick.hidden; };
      if (mine && mine !== cur && mineIdx >= 0 && !tzApplied) {
        tzApplied = true;
        setGD({ tz: mineIdx });
        toast("Timezone set to " + mine + " from this browser");
      }
    } else {
      tzHow.textContent = " · chosen by hand";
      tzLink.textContent = mine ? "follow this browser (" + mine + ")" : "change";
      tzLink.onclick = () => {
        if (mine) { tzApplied = false; setGD({ tzauto: 1 }); pick.hidden = true; }
        else pick.hidden = !pick.hidden;
      };
    }
  };

  // ---- the Flight Tracker card (components/gameday/app_flights.h) -----------
  const FLIGHT_SOURCES = { fr24: "Flightradar24", adsbfi: "adsb.fi", adsblol: "adsb.lol", receiver: "your receiver" };
  const FLIGHT_RADII = { imperial: [5, 10, 15, 25, 50, 100], metric: [5, 10, 25, 50, 100, 150] };
  const COORDS = /^\s*([+-]?\d{1,3}(?:\.\d*)?)\s*(?:,\s*|\s+)([+-]?\d{1,3}(?:\.\d*)?)\s*$/;
  // The panel's settings, or a post not shown yet
  const flightNow = () => {
    const f = (S && S.flights) || {};
    const r = S && S.flyradius !== undefined ? /^(\d+)([a-z]*)$/.exec(S.flyradius) : null;
    return {
      ...f,
      home: S && S.flyhome !== undefined ? (S.flyhome === "none" ? "" : S.flyhome) : f.home || "",
      place: S && S.flyplace !== undefined ? S.flyplace : f.place || "",
      radius: r ? Number(r[1]) : f.radius,
      radius_unit: r ? r[2] || "mi" : f.radius_unit,
      receiver: S && S.flyreceiver !== undefined ? (S.flyreceiver === "none" ? "" : S.flyreceiver) : f.receiver || "",
    };
  };
  // ---- Map landmarks: the project site's files, read by this browser ----
  // Squares of LAND.grid degrees (scripts/build_landmarks.py)
  const LAND_URL = SITE_URL + "/land/1";
  const LAND_WAIT_MS = 15000;
  // The set's caps (landmarks.h) and reach in km
  const LAND = { places: 64, lines: 200, points: 1600, name: 14, off: 32000, reach: 250, lineReach: 160, villages: 30, grid: 4 };
  // key: the rounded home; say: looking, added, none or failed
  const land = { key: "", say: "", n: 0, job: null };
  // Hundredths of a degree, as the panel rounds
  const e2 = (v) => Math.sign(v) * Math.floor((Math.round(Math.abs(v) * 1e4) + 50) / 100);
  const homeKey = (home) => {
    const c = COORDS.exec(home || "");
    return c ? e2(Number(c[1])) + "," + e2(Number(c[2])) : "";
  };
  // A local build's files, set in the browser console
  const landBase = () => {
    try {
      const b = localStorage.getItem("gd.landBase");
      if (b && /^https?:\/\/[^\s]+$/.test(b)) return b.replace(/\/+$/, "");
    } catch (_) {}
    return LAND_URL;
  };
  // Squares in reach of anywhere in the home's square
  const landTiles = (lat, lon) => {
    const g = LAND.grid, a = Math.floor(lat / g) * g, o = Math.floor(lon / g) * g;
    const far = Math.min(85, Math.max(Math.abs(a), Math.abs(a + g)));
    const dy = LAND.reach / 111.32, dx = LAND.reach / (111.32 * Math.cos(far * Math.PI / 180));
    const s = Math.max(-85, a - dy), n = Math.min(85, a + g + dy);
    const w = Math.max(-180, o - dx), e = Math.min(179.9999, o + g + dx);
    const out = [];
    for (let r = Math.floor(s / g); r <= Math.floor(n / g); r++)
      for (let c = Math.floor(w / g); c <= Math.floor(e / g); c++) out.push([r * g, c * g]);
    return out;
  };
  // One square's places and lines; throws on a bad file
  const landTileRead = (buf, lat0, lon0) => {
    const Q = 4000, G = LAND.grid * Q, v = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
    const bad = () => { throw new Error("bad map file"); };
    let at = 16;
    const need = (n) => { if (at + n > buf.length) bad(); };
    const co = (x) => (x < 0 || x > G ? bad() : x);
    const uv = () => {
      let r = 0;
      for (let k = 0; k < 3; k++) {
        need(1);
        const c = buf[at++];
        r |= (c & 127) << (7 * k);
        if (c < 128) return r;
      }
      return bad();
    };
    const zz = () => { const u = uv(); return (u >>> 1) ^ -(u & 1); };
    if (buf.length < 16 || buf[0] !== 71 || buf[1] !== 84 || buf[2] !== 1 || buf[8] !== LAND.grid
        || v.getInt16(4, true) !== lat0 || v.getInt16(6, true) !== lon0) bad();
    const np = v.getUint16(10, true), nl = v.getUint16(12, true), places = [], lines = [];
    const ll = (x, y) => ({ lat: lat0 + y / Q, lon: lon0 + x / Q });
    for (let i = 0; i < np; i++) {
      need(7);
      const x = co(v.getUint16(at, true)), y = co(v.getUint16(at + 2, true)), cls = buf[at + 4], pop = buf[at + 5], n = buf[at + 6];
      at += 7;
      need(n);
      if (cls < 1 || cls > 4 || n < 1 || n > 48) bad();
      let name = "";
      for (let k = 0; k < n; k++) name += String.fromCharCode(buf[at + k] < 32 || buf[at + k] > 126 ? bad() : buf[at + k]);
      at += n;
      places.push({ ...ll(x, y), cls, pop, name });
    }
    for (let i = 0; i < nl; i++) {
      need(1);
      const kind = buf[at++], n = uv();
      if (kind > 2 || n < 2) bad();
      need(4);
      let x = co(v.getUint16(at, true)), y = co(v.getUint16(at + 2, true));
      at += 4;
      const pts = [ll(x, y)];
      for (let k = 1; k < n; k++) {
        x = co(x + zz());
        y = co(y + zz());
        pts.push(ll(x, y));
      }
      lines.push({ kind, pts });
    }
    if (at !== buf.length) bad();
    return { places, lines };
  };
  // Squares near home; "none" without files, null on failure
  const landFiles = async (lat, lon, job) => {
    const ctl = new AbortController();
    job.ctl = ctl;
    const timer = setTimeout(() => ctl.abort(), LAND_WAIT_MS);
    const base = landBase();
    const get = async (path) => {
      const r = await fetch(base + "/" + path, { signal: ctl.signal, referrerPolicy: "no-referrer", credentials: "omit" });
      if (!r.ok) throw new Error("HTTP " + r.status);
      return r;
    };
    try {
      const idx = await (await get("index.json")).json();
      const bits = Uint8Array.from(atob(String(idx.tiles || "")), (c) => c.charCodeAt(0));
      if (idx.format !== 1 || idx.grid !== LAND.grid || bits.length !== 495) return null;
      // Rows from 88 S, 90 columns from 180 W
      const has = ([a, o]) => { const i = (a + 88) / LAND.grid * 90 + (o + 180) / LAND.grid; return (bits[i >> 3] >> (i & 7)) & 1; };
      const want = landTiles(lat, lon).filter(has);
      if (!want.length) return "none";
      const tiles = await Promise.all(want.map(async ([a, o]) =>
        landTileRead(new Uint8Array(await (await get(a + "_" + o + ".bin")).arrayBuffer()), a, o)));
      return { places: tiles.flatMap((t) => t.places), lines: tiles.flatMap((t) => t.lines) };
    } catch (_) {
      return null;
    } finally {
      clearTimeout(timer);
    }
  };
  // Long names: suffixes anywhere, then a leading prefix
  const SHORT_END = { BEACH: "BCH", SPRINGS: "SPGS", GARDENS: "GDNS", HEIGHTS: "HTS", VILLAGE: "VLG", JUNCTION: "JCT",
                      CENTER: "CTR", CENTRE: "CTR", HARBOR: "HBR", HARBOUR: "HBR", MOUNTAIN: "MTN", ISLAND: "IS", CREEK: "CRK" };
  const SHORT_START = { SAINT: "ST", SAINTE: "STE", MOUNT: "MT", FORT: "FT", NORTH: "N", SOUTH: "S", EAST: "E", WEST: "W" };
  const landName = (name) => {
    const raw = typeof name === "string" ? name.normalize("NFD").replace(/[\u0300-\u036f]/g, "") : "";
    if (!raw || !/^[\x20-\x7e]+$/.test(raw)) return "";
    const tidy = (n) => n.replace(/\s+/g, " ").replace(/^[^A-Z0-9]+|[^A-Z0-9]+$/g, "");
    let n = tidy(raw.toUpperCase().replace(/[^A-Z0-9 .'-]/g, ""));
    if (n.length > LAND.name) n = tidy(n.replace(/[A-Z]+/g, (w) => SHORT_END[w] || w));
    if (n.length > LAND.name) n = tidy(n.replace(/^[A-Z]+/, (w) => SHORT_START[w] || w));
    // Too long still: left out, never cut
    return n.length <= LAND.name ? n : "";
  };
  // Douglas-Peucker, finer near home
  const simplify = (pts, k = 1) => {
    if (pts.length < 3) return pts;
    const tol = (p) => k * Math.max(0.15, Math.min(1.5, Math.hypot(p[0], p[1]) / 40));
    const keep = new Uint8Array(pts.length);
    keep[0] = keep[pts.length - 1] = 1;
    const stack = [[0, pts.length - 1]];
    while (stack.length) {
      const [a, b] = stack.pop();
      const [ax, ay] = pts[a], [bx, by] = pts[b];
      const len = Math.hypot(bx - ax, by - ay);
      let far = 0, at = -1;
      for (let i = a + 1; i < b; i++) {
        const [px, py] = pts[i];
        const d = len ? Math.abs((bx - ax) * (ay - py) - (ax - px) * (by - ay)) / len : Math.hypot(px - ax, py - ay);
        if (d - tol(pts[i]) > far) { far = d - tol(pts[i]); at = i; }
      }
      if (at > 0) { keep[at] = 1; stack.push([a, at], [at, b]); }
    }
    return pts.filter((_, i) => keep[i]);
  };
  const segDist = (p, a, b) => {
    const dx = b[0] - a[0], dy = b[1] - a[1], l2 = dx * dx + dy * dy;
    const t = l2 ? Math.max(0, Math.min(1, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / l2)) : 0;
    return Math.hypot(p[0] - a[0] - t * dx, p[1] - a[1] - t * dy);
  };
  const lineLen = (l) => l.reduce((s, p, i) => s + (i ? Math.hypot(p[0] - l[i - 1][0], p[1] - l[i - 1][1]) : 0), 0);
  // Pieces joined end to end, ends within 50 m
  const joinLines = (pieces) => {
    const k = (p) => Math.round(p[0] / 0.05) + "," + Math.round(p[1] / 0.05);
    const ends = new Map();
    const add = (key, l) => { if (!ends.has(key)) ends.set(key, []); ends.get(key).push(l); };
    for (const l of pieces) { add(k(l[0]), l); add(k(l[l.length - 1]), l); }
    const used = new Set(), out = [];
    for (const first of pieces) {
      if (used.has(first)) continue;
      used.add(first);
      let line = first;
      for (const back of [true, false]) {
        for (;;) {
          const end = back ? line[line.length - 1] : line[0];
          const m = (ends.get(k(end)) || []).find((x) => !used.has(x));
          if (!m) break;
          used.add(m);
          const fwd = k(back ? m[0] : m[m.length - 1]) === k(end);
          const pts = fwd ? m : m.slice().reverse();
          line = back ? line.concat(pts.slice(1)) : pts.slice(0, -1).concat(line);
        }
      }
      out.push(line);
    }
    return out;
  };
  // The squares' places and lines as the panel's set (landmarks.h)
  const landmarksBuild = (src, lat0, lon0) => {
    const kx = 111.32 * Math.cos(lat0 * Math.PI / 180), ky = 111.32;
    // The panel's reach box (land_reach_box) and the offsets' limit
    const lim = (LAND.reach + 10) / 111.32 * 4000;
    const limLat = Math.min(LAND.off, Math.floor(lim)), limLon = Math.min(LAND.off, Math.floor(lim / Math.cos(lat0 * Math.PI / 180)));
    const off = (p) => [Math.round(p[1] / ky * 4000), Math.round(p[0] / kx * 4000)];
    const fits = (p, km) => {
      const [a, b] = off(p);
      return Math.hypot(p[0], p[1]) <= km && Math.abs(a) <= limLat && Math.abs(b) <= limLon;
    };
    const xy = (g) => [(g.lon - lon0) * kx, (g.lat - lat0) * ky];
    const KINDS = ["border", "coast", "road"];
    const raw = { border: [], coast: [], road: [] };
    for (const l of src.lines) raw[KINDS[l.kind]].push(l.pts.map(xy));
    // Places: biggest first in each distance band
    const cands = [];
    for (const t of src.places) {
      const p = xy(t), d = Math.hypot(p[0], p[1]), name = landName(t.name);
      if (name && fits(p, t.cls === 1 ? LAND.villages : LAND.reach)) cands.push({ p, d, n: t.pop, cls: t.cls, name });
    }
    cands.sort((a, b) => b.cls - a.cls || b.n - a.n || a.d - b.d);
    const bands = [[], [], [], []];
    for (const c of cands) {
      const all = bands.flat();
      // One label, one place: the bigger keeps it
      if (all.some((o) => o.name === c.name)) continue;
      const band = bands[c.d <= 25 ? 0 : c.d <= 60 ? 1 : c.d <= 120 ? 2 : 3];
      if (band.length < 16) band.push(c);
    }
    const places = bands.flat().slice(0, LAND.places);
    // Lines: chained, cut to the reach, simplified
    const lines = {};
    for (const kd of ["border", "coast", "road"]) {
      const pieces = [];
      for (const l of joinLines(raw[kd])) {
        let run = [];
        for (const p of l.concat([null])) {
          if (p && fits(p, LAND.lineReach)) { run.push(p); continue; }
          if (run.length > 1) pieces.push(run);
          run = [];
        }
      }
      // Coast a little coarser: a mangrove shore reads as rain
      lines[kd] = pieces.map((l) => simplify(l, kd === "coast" ? 2 : 1)).filter((l) => lineLen(l) >= 3);
    }
    // Small islands go, bigger ones farther out
    const ring = (l) => Math.hypot(l[0][0] - l[l.length - 1][0], l[0][1] - l[l.length - 1][1]) < 0.1;
    const near = (l) => l.reduce((m, p) => Math.min(m, Math.hypot(p[0], p[1])), Infinity);
    lines.coast = lines.coast.filter((l) => !ring(l) || lineLen(l) >= Math.max(8, near(l) / 3));
    // A second carriageway or a parallel ramp goes
    const roads = [];
    for (const l of lines.road.sort((a, b) => lineLen(b) - lineLen(a))) {
      const near = l.filter((p) => roads.some((o) => o.some((q, i) => i > 0 && segDist(p, o[i - 1], q) < 0.8))).length;
      if (near < 0.8 * l.length) roads.push(l);
    }
    // Long, near lines first; each kind its share first
    const rank = (ls) => ls.map((l) => ({ l, s: lineLen(l) / (1 + near(l) / 40) })).sort((a, b) => b.s - a.s).map((x) => x.l);
    const kinds = [[1, rank(lines.coast), 0.35], [0, rank(lines.border), 0.25], [2, rank(roads), 0.4]];
    const segs = [], taken = new Set();
    let npt = 0;
    for (const share of [true, false]) {
      for (const [kd, ls, part] of kinds) {
        let mine = 0, minePts = 0;
        for (const l of ls) {
          if (taken.has(l)) continue;
          const parts = Math.ceil((l.length - 1) / 254), pts = l.length + parts - 1;
          if (segs.length + parts > LAND.lines || npt + pts > LAND.points) continue;
          if (share && (mine + parts > LAND.lines * part || minePts + pts > LAND.points * part)) continue;
          taken.add(l);
          mine += parts;
          minePts += pts;
          for (let i = 0; i < l.length - 1; i += 254) {
            const s = l.slice(i, i + 255);
            segs.push({ kd, l: s });
            npt += s.length;
          }
        }
      }
    }
    const buf = new DataView(new ArrayBuffer(16 + places.length * (6 + LAND.name) + segs.length * 2 + npt * 4));
    let at = 0;
    const u8 = (v) => buf.setUint8(at++, v);
    const i16 = (v) => { buf.setInt16(at, v, true); at += 2; };
    [71, 76, 2, 0].forEach(u8);
    [e2(lat0), e2(lon0), places.length, segs.length, npt, LAND.reach].forEach(i16);
    for (const c of places) {
      off(c.p).forEach(i16);
      u8(c.cls);
      u8(c.name.length);
      for (let i = 0; i < LAND.name; i++) u8(i < c.name.length ? c.name.charCodeAt(i) : 0);
    }
    for (const x of segs) { u8(x.kd); u8(x.l.length); }
    for (const x of segs) for (const p of x.l) off(p).forEach(i16);
    return new Uint8Array(buf.buffer);
  };
  // The panel's home, as its state last said
  const panelKey = () => homeKey((D && D.flights && D.flights.home) || "");
  const landSend = async (key, bytes) => {
    for (let i = 0; i < 2; i++) {
      try {
        const r = await fetch("/gameday/landmarks", { method: "POST", headers: { "Content-Type": "application/octet-stream" }, body: bytes });
        if (r.ok) return Number((await r.json()).places) || 0;
        // Another home: dropped, unless the home post is still landing
        if (r.status === 409 && i === 0 && land.key === key) { await new Promise((res) => setTimeout(res, 1500)); continue; }
        if (r.status === 409) return -1;
      } catch (_) {
        // As a refusal
      }
      return null;
    }
    return -1;
  };
  // posted: the home's own post, if just set
  const landFor = async (home, posted, force) => {
    const key = homeKey(home);
    if (!key) return;
    if (land.key === key && land.say === "looking") return;
    if (!force && key === panelKey() && D && D.landmarks === "ok") return;
    // A lookup for another home stops
    if (land.job) { land.job.stopped = true; if (land.job.ctl) land.job.ctl.abort(); }
    const job = { stopped: false, ctl: null };
    Object.assign(land, { key, say: "looking", job });
    renderAll();
    const [la, lo] = key.split(",").map((v) => Number(v) / 100);
    const src = await landFiles(la, lo, job);
    if (job.stopped) return;
    const bytes = src && src !== "none" ? landmarksBuild(src, la, lo) : null;
    // A set with no places and no lines
    const none = src === "none" || (bytes && bytes.length <= 16);
    const ok = bytes && !none && (!posted || (await posted));
    const n = ok ? await landSend(key, bytes) : null;
    if (job.stopped) return;
    land.job = null;
    if (n === -1) Object.assign(land, { key: "", say: "" });
    else Object.assign(land, { say: none ? "none" : n === null ? "failed" : "added", n });
    renderAll();
    scheduleState(APPLY_MS + 100);
  };
  const renderMarks = (home) => {
    const row = $("#flightMarks");
    row.hidden = !home;
    if (!home) return;
    const key = homeKey(home);
    const mine = land.key === key ? land.say : "";
    const towns = (n) => n + (n === 1 ? " town or city." : " towns and cities.");
    const ok = S.landmarks === "ok" && key === panelKey();
    $("#flightMarksSay").textContent =
      mine === "looking" ? "Adding map landmarks..."
        : mine === "added" ? "Map landmarks added: " + towns(land.n)
          : mine === "failed" ? "Couldn't load map landmarks. The radar works without them."
            : mine === "none" ? "There are no map landmarks for this area yet."
              : ok ? "Map landmarks: " + towns(Number(S.landmarks_n) || 0)
                : "On four panels in a row or two rows of two, the flight radar beside the card can show nearby towns, roads and borders.";
    const go = $("#flightMarksGo");
    go.hidden = mine === "looking" || mine === "added" || mine === "none" || (ok && mine !== "failed");
    go.textContent = mine === "failed" ? "Try again" : "Add landmarks";
    go.onclick = () => landFor(home, null, true);
  };

  // ---- the home search
  const flightMsg = (t) => { const m = $("#flightMsg"); m.textContent = t || ""; m.hidden = !t; };
  const setHome = (lat, lon, place) => {
    flightMsg("");
    $("#flightPicks").hidden = true;
    $("#flightWhere").value = "";
    const home = lat.toFixed(4) + "," + lon.toFixed(4);
    landFor(home, setGD({ flyhome: home, flyplace: place || "" }), false);
  };
  const findPlace = async () => {
    const q = $("#flightWhere").value.trim();
    const picks = $("#flightPicks");
    picks.hidden = true;
    if (!q) { flightMsg("Type a town, a ZIP code, or a latitude and longitude."); return; }
    const c = COORDS.exec(q);
    if (c) {
      const lat = Number(c[1]), lon = Number(c[2]);
      if (Math.abs(lat) > 90 || Math.abs(lon) > 180 || (lat === 0 && lon === 0)) {
        flightMsg("Latitude goes from -90 to 90 and longitude from -180 to 180.");
        return;
      }
      setHome(lat, lon, "");
      return;
    }
    flightMsg("Looking it up...");
    let found = [];
    try {
      // Open-Meteo's place search: keyless, from this browser.
      const r = await fetch("https://geocoding-api.open-meteo.com/v1/search?count=5&language=en&format=json&name=" + encodeURIComponent(q));
      if (!r.ok) throw new Error("HTTP " + r.status);
      found = ((await r.json()).results || []).filter((x) => typeof x.latitude === "number" && typeof x.longitude === "number");
    } catch (_) {
      flightMsg("Couldn't reach the place search. Type the latitude and longitude instead, like 40.64, -73.78.");
      return;
    }
    if (!found.length) { flightMsg("Nothing found for \u201c" + q + "\u201d. Try a town and state, or a ZIP code."); return; }
    const label = (x) => [x.name, x.admin1, x.country].filter((v, i, all) => v && all.indexOf(v) === i).join(", ");
    if (found.length === 1) { setHome(found[0].latitude, found[0].longitude, label(found[0])); return; }
    flightMsg("");
    picks.innerHTML = "";
    for (const x of found) {
      const b = el("button", "btn", label(x));
      b.onclick = () => setHome(x.latitude, x.longitude, label(x));
      picks.append(b);
    }
    picks.hidden = false;
  };
  $("#flightFind").onclick = findPlace;
  $("#flightWhere").onkeydown = (e) => { if (e.key === "Enter") findPlace(); };
  $("#flightClear").onclick = () => setGD({ flyhome: "none" });
  $("#flightRadius").onchange = () => setGD({ flyradius: $("#flightRadius").value });
  const saveRx = () => {
    const v = $("#flightRx").value.trim();
    if (/\s/.test(v) || v.length > 95) { flightMsg("A receiver's address has no spaces, like 192.168.1.50."); return; }
    flightMsg("");
    setGD({ flyreceiver: v || "none" });
  };
  $("#flightRxSave").onclick = saveRx;
  $("#flightRx").onkeydown = (e) => { if (e.key === "Enter") saveRx(); };
  // ---- view timing and the tails to follow
  const FLIGHT_VIEWS = [["flightCardSec", "cardsec", "flycardsec"], ["flightListSec", "listsec", "flylistsec"], ["flightTrackSec", "tracksec", "flytracksec"], ["flightQrSec", "qrsec", "flyqrsec"], ["flightWxSec", "wxsec", "flywxsec"]];
  const FLIGHT_SECS = [3, 5, 8, 10, 15, 20, 30, 45, 60, 120];
  const TAILS_MAX = 8;
  for (const [id, , key] of FLIGHT_VIEWS) $("#" + id).onchange = () => setGD({ [key]: $("#" + id).value });
  // [{reg, live, ago}], or the list just sent
  const tailsNow = () => {
    const had = (S && S.flights && S.flights.tails) || [];
    if (!S || S.flytails === undefined) return had;
    return S.flytails.split(",").filter((r) => r && r !== "none").map((reg) => had.find((t) => t.reg === reg) || { reg });
  };
  const sendTails = (regs) => setGD({ flytails: regs.join(",") || "none" });
  const tailMsg = (t) => { $("#flightTailMsg").textContent = t; $("#flightTailMsg").hidden = !t; };
  const addTail = () => {
    const box = $("#flightTail");
    const reg = box.value.toUpperCase().replace(/\s/g, "");
    const regs = tailsNow().map((t) => t.reg);
    if (!/^[A-Z0-9][A-Z0-9-]{0,6}[A-Z0-9]$/.test(reg)) { tailMsg("A tail number is 2 to 8 letters and digits, like N123AB."); return; }
    if (regs.some((r) => r.replace(/-/g, "") === reg.replace(/-/g, ""))) { tailMsg(reg + " is already on the list."); return; }
    if (regs.length >= TAILS_MAX) { tailMsg("The list holds " + TAILS_MAX + " tail numbers. Remove one first."); return; }
    tailMsg("");
    box.value = "";
    sendTails([...regs, reg]);
  };
  $("#flightTailAdd").onclick = addTail;
  $("#flightTail").onkeydown = (e) => { if (e.key === "Enter") addTail(); };
  const tailSay = (t) => {
    if (t.live) return "Heard now";
    if (t.ago === undefined) return "Not heard yet";
    const m = Math.round(t.ago / 60);
    return "Last heard " + (m < 60 ? m + " min" : Math.round(m / 60) + " h") + " ago";
  };
  let tailsDrawn = "";
  const renderFlightViews = () => {
    const f = S.flights;
    for (const [id, field, key] of FLIGHT_VIEWS) {
      const sel = $("#" + id);
      const v = S[key] !== undefined ? S[key] : f[field] === undefined ? (field === "wxsec" ? 0 : 8) : f[field];
      const secs = FLIGHT_SECS.includes(v) || v === 0 ? FLIGHT_SECS : [...FLIGHT_SECS, v].sort((a, b) => a - b);
      if (sel.dataset.secs !== secs.join()) {
        sel.dataset.secs = secs.join();
        sel.innerHTML = "";
        if (field === "listsec" || field === "qrsec") sel.add(new Option("Off", "0"));
        if (field === "wxsec") sel.add(new Option("If no planes", "0"));
        for (const s of secs) sel.add(new Option(s + " seconds", String(s)));
      }
      if (document.activeElement !== sel) sel.value = String(v);
    }
    const tails = tailsNow();
    const drawn = JSON.stringify(tails.map((t) => [t.reg, tailSay(t)]));
    if (drawn === tailsDrawn) return;
    tailsDrawn = drawn;
    const box = $("#flightTails");
    box.innerHTML = "";
    for (const t of tails) {
      const row = document.createElement("div");
      row.className = "ctl";
      const label = document.createElement("label");
      label.textContent = t.reg;
      const small = document.createElement("small");
      small.textContent = tailSay(t);
      label.append(small);
      const del = document.createElement("button");
      del.className = "btn";
      del.textContent = "Remove";
      del.setAttribute("aria-label", "Remove " + t.reg);
      del.onclick = () => sendTails(tailsNow().map((x) => x.reg).filter((r) => r !== t.reg));
      row.append(label, del);
      box.append(row);
    }
  };
  // Planespotters' photo of the card's plane, read by this browser
  const PHOTO_API = "https://api.planespotters.net/pub/photos/";
  const PHOTO_RETRY_MS = 60000;
  const flightPhotos = new Map();  // by hex: {photo}, {pending} or {failed}
  const photoAt = async (path) => {
    const r = await fetch(PHOTO_API + path);
    if (!r.ok) throw new Error("HTTP " + r.status);
    const p = ((await r.json()).photos || [])[0];
    const t = p && (p.thumbnail_large || p.thumbnail);
    if (!t || typeof t.src !== "string" || !/^https:\/\//.test(t.src)) return null;
    const link = typeof p.link === "string" && /^https:\/\//.test(p.link) ? p.link : "";
    return { src: t.src, link, by: typeof p.photographer === "string" ? p.photographer : "" };
  };
  const showFlightPhoto = (hex, reg, label) => {
    const fig = $("#flightPhoto");
    const key = hex || (reg ? "reg:" + reg : "");
    const got = key ? flightPhotos.get(key) : undefined;
    if (key && (!got || (got.failed && Date.now() - got.failed >= PHOTO_RETRY_MS))) {
      flightPhotos.set(key, { pending: true });
      (async () => (hex && (await photoAt("hex/" + encodeURIComponent(hex))))
        || (reg ? photoAt("reg/" + encodeURIComponent(reg)) : null))()
        .then((photo) => flightPhotos.set(key, { photo }), () => flightPhotos.set(key, { failed: Date.now() }))
        .then(() => renderFlights());
    }
    const p = got && got.photo;
    if (!p) { fig.hidden = true; return; }
    const img = $("#flightPhotoImg");
    if (img.getAttribute("src") !== p.src) img.src = p.src;
    img.alt = "Photo of " + label;
    const by = $("#flightPhotoBy");
    by.textContent = "Photo: " + (p.by ? p.by + ", " : "") + "Planespotters.net";
    for (const a of [$("#flightPhotoLink"), by])
      if (p.link) a.href = p.link; else a.removeAttribute("href");
    $("#flightPhotoOf").textContent = label;
    fig.hidden = false;
  };
  // ---- followed flights (components/gameday/follow.h)
  const FOLLOW_MAX = 4;
  const FOLLOW_SETS = [["followStart", "start", "flyfolstart"], ["followKeep", "keep", "flyfolkeep"], ["followStay", "stay", "flyfolstay"], ["followSec", "sec", "flyfolsec"], ["followSpeed", "speed", "flyfolspeed"]];
  for (const s of FLIGHT_SECS) $("#followSec").add(new Option(s + " seconds", String(s)));
  for (const [id, , key] of FOLLOW_SETS) $("#" + id).onchange = () => setGD({ [key]: $("#" + id).value });
  const followRow = (p) => [p.name, p.flight, p.dep || 0, p.arr || 0].join(",");
  // [{name, flight, dep, arr, state}], or the list just sent
  const followNow = () => {
    const had = (S && S.flights && S.flights.follow && S.flights.follow.people) || [];
    if (!S || S.flyfollow === undefined) return had;
    return S.flyfollow.split(";").filter((r) => r && r !== "none").map((r) => {
      const [name, flight, dep, arr] = r.split(",");
      return had.find((p) => followRow(p) === r) || { name, flight, dep: Number(dep), arr: Number(arr) };
    });
  };
  const sendFollow = (people) => setGD({ flyfollow: people.map(followRow).join(";") || "none" });
  const followMsg = (t) => { $("#followMsg").textContent = t; $("#followMsg").hidden = !t; };
  const epochOf = (id) => { const v = $(id).value; return v ? Math.floor(new Date(v).getTime() / 1000) : 0; };
  $("#followForm").onsubmit = async (e) => {
    e.preventDefault();
    const name = $("#followName").value.trim();
    const flight = $("#followFlight").value.toUpperCase().replace(/[\s-]/g, "");
    const dep = epochOf("#followDep"), arr = epochOf("#followArr");
    const people = followNow();
    if (!name || /[,;]/.test(name) || /[^\x20-\x7e\xa0-\xff]/.test(name)) { followMsg("Type a name of up to 11 letters."); return; }
    if (!/^([A-Z]{3}|[A-Z][A-Z0-9]|[0-9][A-Z])[0-9]{1,5}[A-Z]{0,2}$/.test(flight) || flight.length > 8) { followMsg("Type a flight number, like DL1234."); return; }
    if (arr && !dep) { followMsg("Add the departure time too."); return; }
    if (arr && arr <= dep) { followMsg("The arrival has to be after the departure."); return; }
    if (people.length >= FOLLOW_MAX) { followMsg("The list holds " + FOLLOW_MAX + " flights. Remove one first."); return; }
    followMsg("");
    const n = people.length;
    await sendFollow([...people, { name, flight, dep, arr }]);
    // The panel knows the airlines: see whether it kept it
    setTimeout(async () => {
      try {
        const got = (await (await fetch("/gameday/state?_=" + Date.now(), { cache: "no-store" })).json()).flights.follow.people;
        if (got.length > n) { $("#followForm").reset(); return; }
        followMsg("The display doesn't know the airline in " + flight + ". Try its three-letter code, like DAL1234.");
      } catch (_) { /* the page already says when the panel is gone */ }
    }, APPLY_MS + 200);
  };
  $("#followSample").onclick = () => setGD({ flyfolsample: S.flights.follow.sample ? "0" : "1" });
  // The online script that reads the calendar (flighty/ in the repository)
  const linkMsg = (t) => { $("#linkMsg").textContent = t; $("#linkMsg").hidden = !t; };
  $("#linkForm").onsubmit = (e) => {
    e.preventDefault();
    const url = $("#linkUrl").value.trim();
    if (!/^https:\/\/script\.google\.com\/.*\/s\/[\w-]{20,127}\/exec$/.test(url)) {
      linkMsg("Paste the web app address from Google. It starts with https://script.google.com and ends with /exec.");
      return;
    }
    linkMsg("");
    $("#linkUrl").value = "";
    setGD({ flylink: url });
  };
  $("#linkRead").onclick = () => setGD({ flylinkread: "1" });
  $("#linkOff").onclick = () => setGD({ flylink: "none" });
  $("#linkNameForm").onsubmit = (e) => { e.preventDefault(); $("#linkName").blur(); };
  $("#linkName").onchange = () => { const v = $("#linkName").value.trim(); if (v) setGD({ flylinkname: v }); };
  const linkSay = (l) => {
    if (!l.on) return "Not connected. The setup steps are in the project's flighty folder.";
    if (l.status === "waiting") return "Connecting…";
    if (l.status === "no_calendar") return "The script answers, but finds no calendar by the name it was given.";
    const ago = l.ago === undefined ? "" : l.ago < 90 ? "just now" : Math.round(l.ago / 60) + " minutes ago";
    if (l.status === "failing") return "Can't read the calendar" + (ago ? ". Last read " + ago : ". Check the address and that the script lets anyone open it") + ".";
    const n = l.flights.length;
    return "Read " + ago + ". " + (n ? n + (n === 1 ? " flight" : " flights") : "No flights") + " coming up." +
      (l.unread ? " " + l.unread + (l.unread === 1 ? " event wasn't" : " events weren't") + " understood." : "");
  };
  const renderLink = (l) => {
    $("#linkSay").textContent = linkSay(l);
    $("#linkOff").hidden = $("#linkRead").hidden = !l.on;
    $("#linkForm").hidden = l.on;
    $("#linkNameForm").hidden = !l.on;
    if (document.activeElement !== $("#linkName")) $("#linkName").value = S.flylinkname !== undefined ? S.flylinkname : l.name;
    $("#linkPeople").replaceChildren(...(l.flights || []).map((p) => {
      const row = el("div", "ctl"), label = el("label", "", p.name);
      label.append(el("small", "", followSay(p)));
      row.append(label);
      return row;
    }));
  };
  const followSay = (p) => {
    const at = (t) => new Date(t * 1000).toLocaleString([], { month: "short", day: "numeric", hour: "numeric", minute: "2-digit" });
    const when = { air: "In the air", lost: "In the air, no recent position", landed: "Landed", before: "Leaving soon" }[p.state];
    return p.flight + (when ? ". " + when : "") + (p.dep ? ". Departs " + at(p.dep) : ". Any day it flies");
  };
  let followDrawn = "";
  const renderFollow = () => {
    const f = S && S.flights && S.flights.follow;
    $("#followCard").hidden = !f;
    if (!f) return;
    for (const [id, field, key] of FOLLOW_SETS) {
      const sel = $("#" + id);
      const v = String(S[key] !== undefined ? S[key] : field === "stay" ? Number(f.stay) : f[field]);
      if (![...sel.options].some((o) => o.value === v)) sel.add(new Option(v, v));
      if (document.activeElement !== sel) sel.value = v;
    }
    $("#followSample").textContent = f.sample ? "Stop" : "Show samples";
    const link = f.link;
    for (const id of ["linkLabel", "linkForm", "linkPeople"]) $("#" + id).hidden = !link;
    if (link) renderLink(link);
    const people = followNow(), all = people.concat((link && link.flights) || []);
    const up = all.filter((p) => p.state === "air" || p.state === "lost").length;
    $("#followSum").textContent = !all.length ? "Nobody yet" : up ? up + " in the air" : all.length + (all.length === 1 ? " flight" : " flights");
    const drawn = JSON.stringify(people.map((p) => [p.name, followSay(p)]));
    if (drawn === followDrawn) return;
    followDrawn = drawn;
    const box = $("#followPeople");
    box.innerHTML = "";
    people.forEach((p, i) => {
      const row = el("div", "ctl"), label = el("label", "", p.name), del = el("button", "btn", "Remove");
      label.append(el("small", "", followSay(p)));
      del.type = "button";
      del.setAttribute("aria-label", "Remove " + p.name + ", " + p.flight);
      del.onclick = () => sendFollow(followNow().filter((_, k) => k !== i));
      row.append(label, del);
      box.append(row);
    });
  };
  let flightRadii = "";
  const renderFlights = () => {
    renderFollow();
    const card = $("#flightCard");
    card.hidden = !S || !S.flights;
    if (card.hidden) return;
    const f = flightNow();
    const where = f.home ? (f.place ? f.place + " (" + f.home.replace(",", ", ") + ")" : f.home.replace(",", ", ")) : "";
    $("#flightSum").textContent = f.home ? f.place || f.home.replace(",", ", ") : "No location yet";
    $("#flightHomeRow").hidden = !f.home;
    $("#flightHome").textContent = where;
    renderMarks(f.home);
    renderFlightViews();
    const unit = f.units === "metric" ? "km" : "mi";
    const opts = FLIGHT_RADII[f.units === "metric" ? "metric" : "imperial"].map((n) => [n + unit, n + " " + unit]);
    const cur = f.radius + (f.radius_unit || "mi");
    if (!opts.some((o) => o[0] === cur)) opts.push([cur, f.radius + " " + (f.radius_unit || "mi")]);
    const key = opts.map((o) => o[0]).join("|");
    const sel = $("#flightRadius");
    if (flightRadii !== key) {
      flightRadii = key;
      sel.innerHTML = "";
      for (const [v, t] of opts) sel.add(new Option(t, v));
    }
    if (document.activeElement !== sel) sel.value = cur;
    const rx = $("#flightRx");
    if (document.activeElement !== rx) rx.value = f.receiver;
    const n = Number(f.planes) || 0;
    const reach = (d) => d + " " + (f.radius_unit || "mi");
    const from = FLIGHT_SOURCES[f.source] || "";
    // Near the 180th meridian it skips Flightradar24
    const backup = (f.source === "adsbfi" || f.source === "adsblol") && f.fr24 !== "skip";
    const shown = S.display_now === "flights";
    let line = !f.home ? "Set a home location to see the planes near it."
      : f.status === "failing" ? "Can't reach the flight data right now. The panel keeps trying."
        : f.status === "ok" || f.status === "wide" ? (f.status === "wide"
          ? "No planes within " + reach(f.radius) + "; showing the nearest, up to " + reach(f.wide) + " away"
          : n === 0 ? "No planes nearby right now" + (f.wide ? ", out to " + reach(f.wide) : "")
            : n + (n === 1 ? " plane" : " planes") + " nearby")
          + (from ? ", from " + from + (backup ? " while Flightradar24 is out" : "") : "") + "."
          : f.status === "old" && !shown ? "Not reading planes now: the panel reads them only while they are on it."
            : "Looking for planes.";
    if (f.home && !shown) line += " The clock is up for the night hours, and the planes come back after them.";
    $("#flightNow").textContent = line;
    const live = (f.status === "ok" || f.status === "wide") && n > 0;
    showFlightPhoto(live ? f.nearest_hex || "" : "", live ? f.nearest_reg || "" : "", f.nearest || f.nearest_reg || "");
  };


  const renderAll = () => {
    renderGone();
    renderFlights();
    renderSettings();
    renderPanels();
    renderTime();
    if (S && S.name) {
      // Its six characters tell two panels' tabs apart
      const tail = S.name.includes("-") ? S.name.slice(S.name.lastIndexOf("-") + 1) : "";
      document.title = "Flight display" + (tail ? " " + tail : "");
    }
    if (S && S.name) {
      $("#hostname").textContent = S.name + ".local";
      // Its six characters tell two panels' tabs apart
      const tail = S.name.includes("-") ? S.name.slice(S.name.lastIndexOf("-") + 1) : "";
      document.title = "Flight display" + (tail ? " " + tail : "");
    }
    renderData();
    renderHealth();
    renderWifi();
  };

  const renderData = () => {
    const kb = S && S.read_kb;
    if (kb == null) { $("#dataUsed").textContent = ""; return; }
    const size = kb < 1000 ? kb + " KB" : (kb / 1000).toFixed(kb < 100000 ? 1 : 0) + " MB";
    const reads = S.reads || 0;
    $("#dataUsed").textContent = size + " in " + reads + (reads === 1 ? " read" : " reads");
  };

  // The health block (components/gameday/health.h). Firmware before it sends
  // none, and the rows stay hidden.
  const RESTARTS = {
    power: "Power on", restart: "Restart", update: "Update", crash: "Crash", watchdog: "Froze (watchdog)",
    brownout: "Power dip (brownout)", usb: "USB reset",
  };
  const restartName = (k) => RESTARTS[k] || "Other";
  // The Wi-Fi history (components/gameday/wifi_history.h). Firmware before it
  // sends none, and the rows stay hidden.
  const WIFI_CAUSES = {
    signal: "signal lost", router: "dropped by the router", password: "sign-in refused",
    roam: "moved to another access point", other: "other",
  };
  const span = (s) => {
    if (s < 60) return s + " s";
    const m = Math.round(s / 60);
    if (m < 60) return m + " min";
    const h = Math.floor(m / 60);
    if (h < 24) return h + " h" + (m % 60 ? " " + (m % 60) + " min" : "");
    return Math.floor(h / 24) + " d" + (h % 24 ? " " + (h % 24) + " h" : "");
  };
  // An empty health block (the firmware's fallback when it doesn't fit its
  // buffer) counts as none.
  const healthOf = () => (S && S.health && S.health.up != null ? S.health : null);
  const renderHealth = () => {
    const h = healthOf();
    $("#health").hidden = !h;
    if (!h) return;
    $("#hStart").textContent = restartName(h.start) + ", " + span(h.up) + " ago";
    $("#hBoots").textContent = h.boots > 1 ? "Start " + h.boots + " since the power came on" : "";
    $("#hFault").textContent = !h.fault ? "None"
      : restartName(h.fault) + (h.fault_ago != null ? ", " + span(h.fault_ago) + " ago" : "");
    $("#hHeap").textContent = Math.round(h.heap_kb) + " KiB, largest piece " + Math.round(h.block_kb) + " KiB";
    const answer = (code, ago) => (code === 200 ? "OK" : code === 0 ? "No answer" : "HTTP " + code) + ", " + span(ago) + " ago";
    $("#hFlights").textContent = h.flights == null ? "None yet" : answer(h.flights, h.flights_ago);
    const chan = { stable: "stable", beta: "beta" }[h.channel];
    // The build time comes in Unix seconds; shown in the browser's own time
    const b = h.built ? new Date(h.built * 1000) : null;
    const builtText = b ? b.toLocaleDateString([], { month: "short", day: "numeric" }) + ", " +
      b.toLocaleTimeString([], { hour: "numeric", minute: "2-digit" }) : "";
    $("#hFw").textContent = (h.version || "") + (chan ? " " + chan : "") + (builtText ? ", built " + builtText : "");
    // Live here, so they no longer wait on the RSSI and heap sensors, which
    // are off until someone turns them on in Home Assistant. The Wi-Fi
    // object, when there is one, fills in the signal.
    if (!S.wifi) $("#rssi").textContent = h.rssi != null ? h.rssi + " dBm" : "Not connected";
    $("#psram").textContent = h.psram_kb ? Math.round(h.psram_kb) + " KiB" : "";
    renderGuard(h);
  };

  // Heat and power protection (components/gameday/guard.h). heat is the
  // dimming step, power "capped" after two brownout restarts in a row.
  const HEAT_PERCENT = [100, 70, 45, 25];
  const renderGuard = (h) => {
    const hasGuard = h && h.heat != null;
    $("#hTempRow").hidden = !hasGuard || h.temp == null;
    $("#hPowerRow").hidden = !hasGuard;
    const capped = hasGuard && h.power === "capped";
    const hot = hasGuard && h.heat > 0;
    $("#guard").hidden = !capped && !hot;
    $("#guard").classList.toggle("power", capped);
    if (!hasGuard) return;
    const pct = HEAT_PERCENT[Math.min(h.heat, HEAT_PERCENT.length - 1)];
    if (h.temp != null) $("#hTemp").textContent = Math.round(h.temp) + " C" + (hot ? ", dimmed to " + pct + "%" : "");
    $("#hPower").textContent = (h.brownouts || 0) + (capped ? ", brightness capped" : "");
    $("#guardClear").hidden = !capped;
    if (capped) {
      $("#guardName").textContent = "Check the power supply";
      $("#guardText").textContent = "The panel restarted twice in a row because its power dipped, so its brightness is held down. "
        + "Use the power supply that came with it, not a phone charger or a USB port, then press Clear.";
    } else if (hot) {
      $("#guardName").textContent = "Too warm, dimming";
      $("#guardText").textContent = "The panel is running hot, so it is at " + pct + "% of its brightness until it cools. "
        + "Keep it out of direct sun and give it some air behind it.";
    }
  };
  $("#guardClear").onclick = async () => {
    await doAction("power_ok");
    scheduleState(300);
  };
  // The history across the full width (a day at most), newest at the right,
  // gaps where the panel was off Wi-Fi (a red tick along the bottom). -95 to
  // -35 dBm bottom to top.
  const drawSpark = (svg, hist, step) => {
    const W = hist.length, H = 48, NS = "http://www.w3.org/2000/svg";
    const y = (v) => (H - 2 - (Math.min(-35, Math.max(-95, v)) + 95) / 60 * (H - 4)).toFixed(1);
    let d = "", gaps = "", lo = 0, hi = -127, weak = 0, n = 0;
    hist.forEach((v, i) => {
      const x = i;
      if (v == null) { gaps += "M" + x + " " + (H - 3) + "V" + H; return; }
      d += (i > 0 && hist[i - 1] != null ? "L" : "M") + x + " " + y(v);
      if (i === hist.length - 1 || hist[i + 1] == null) d += "h0.01";  // a lone point still shows
      lo = Math.min(lo, v); hi = Math.max(hi, v); n++;
      if (v < -75) weak++;
    });
    const path = (cls, p) => {
      const e = document.createElementNS(NS, "path");
      e.setAttribute("class", cls);
      e.setAttribute("d", p);
      e.setAttribute("vector-effect", "non-scaling-stroke");
      return e;
    };
    svg.setAttribute("viewBox", "0 0 " + (W - 1) + " " + H);
    svg.replaceChildren(path("th", "M0 " + y(-75) + "H" + W));
    if (gaps) svg.appendChild(path("gap", gaps));
    if (d) svg.appendChild(path("ln", d));
    svg.setAttribute("aria-label", n ? "Signal over the last " + span(W * step) + ": " + lo + " to " + hi
      + " dBm" + (weak ? ", weak for " + span(weak * step) : "") : "No signal readings yet");
  };
  const renderWifi = () => {
    renderDevicePeek();
    const w = S && S.wifi;
    $("#wifiDiag").hidden = !w;
    if (!w) return;
    $("#rssi").textContent = w.rssi != null ? w.rssi + " dBm" : "Not connected";
    $("#wifiWeak").hidden = !w.weak;
    const hist = w.hist || [], step = w.step || 300;
    $("#wifiSparkBox").hidden = hist.length < 2;
    if (hist.length >= 2) {
      drawSpark($("#wifiSpark"), hist, step);
      $("#wifiFrom").textContent = (hist.length * step >= 86400 ? "24 h" : span(hist.length * step)) + " ago";
    }
    // Up less than a day (by the history), every drop since start is in the day.
    const day = hist.length > 0 && hist.length * step < 86400;
    const count = day ? w.drops : w.day;
    $("#wifiDrops").textContent = (count || "None") + (count ? (day ? " since start" : " in 24 h") : "");
    const causes = Object.entries(w.causes || {}).filter(([k]) => k !== "roam");
    let line = "";
    if (w.last) {
      line = "Last: " + (WIFI_CAUSES[w.last] || "other") + ", " + span(w.last_ago) + " ago"
        + (w.last_down != null ? ", back in " + span(w.last_down) : "");
      if (causes.length > 1) line += ". " + causes.map(([k, c]) => c + " " + (WIFI_CAUSES[k] || k)).join(", ");
    }
    $("#wifiLast").textContent = line;
  };

  const showRestart = (line) => {
    restart = line;
    renderGone();
  };
  // Reboot, the resets and the panel picker are far down the page; the line is at the top.
  const toBoard = () => window.scrollTo({ top: 0, behavior: "smooth" });
  // tried: the version an install wants, "" for a restart
  const waitForReboot = (fromVersion, line, tried = "") => {
    const started = Date.now();
    let sawDown = false;
    // The reload below opens a new stream
    closeStream();
    showRestart(line);
    // Ask the device which version it runs; reload as soon as that changes.
    // A connection to a rebooting device can hang, so each probe gets 1.5s.
    const tick = async () => {
      const ctl = new AbortController();
      const timer = setTimeout(() => ctl.abort(), 1500);
      try {
        // detail=all carries current_version; the plain state does not
        const r = await fetch("/update/Firmware?detail=all&_=" + Date.now(), { cache: "no-store", signal: ctl.signal });
        if (r.ok) {
          const j = await r.json();
          const changed = j.current_version && fromVersion !== "" && j.current_version !== fromVersion;
          const settled = !String(j.state || "").toUpperCase().includes("INSTALLING");
          // Once the device has been seen down, a settled answer means it is back.
          if (changed || (sawDown && settled)) { location.reload(); return; }
          // Up all along, same version, not installing: it didn't install
          if (tried && settled && !sawDown && j.current_version === fromVersion) { installMissed(j, tried); return; }
        }
      } catch (_) { sawDown = true; }
      clearTimeout(timer);
      if (Date.now() - started < 5 * 60 * 1000) { setTimeout(tick, 2000); return; }
      // Not back in five minutes: stop saying it's restarting and listen again.
      restart = "";
      renderGone();
      // An install that never restarted the panel didn't happen: the firmware
      // box goes back to what the panel offers.
      if (installing) {
        installing = false;
        if (ents[byName["Firmware"]]) renderUpdate(ents[byName["Firmware"]]);
      }
      connect();
    };
    setTimeout(tick, 3000);
  };
  // Say so now and bring Install back
  const installMissed = (j, tried) => {
    restart = "";
    renderGone();
    installing = false;
    fwMissed = tried;
    const uid = byName["Firmware"];
    if (uid) {
      ents[uid] = Object.assign(ents[uid] || {}, j, { id: uid });
      renderUpdate(ents[uid]);
    }
    toast("The update didn't install");
    connect();
  };
  // Both resets blank the saved network, so the panel comes back as its own
  // setup hotspot and never on this one. Stop asking it.
  const intoSetup = (why) => {
    stopped = true;
    closeStream();
    clearInterval(pollTimer);
    clearTimeout(stateTimer);
    const tail = S && S.name && S.name.includes("-") ? S.name.slice(S.name.lastIndexOf("-") + 1) : "";
    showRestart(why + " To set it up again, join its \"Flight Setup" + (tail ? " " + tail : "") + "\" Wi-Fi.");
  };

  // ---- check for updates -----------------------------------------------------
  // The device only sends a state event when the result changes, so "no update"
  // after a check would look like nothing happened. Ask for the result directly.
  const checkForUpdates = async (btn) => {
    const uid = byName["Firmware"];
    btn.disabled = true;
    const label = btn.textContent;
    btn.textContent = "Checking";
    $("#fw").hidden = false;
    $("#fwText").textContent = "Checking for updates";
    $("#fwSub").textContent = "";
    $("#fwInstall").hidden = true;
    fwChecking = true;
    fetchState();  // Follow beta may have moved on another page
    await new Promise((r) => setTimeout(r, 4000));
    // A panel that lost power never closes the connection, so give up on it.
    const ctl = new AbortController();
    const timer = setTimeout(() => ctl.abort(), 8000);
    try {
      // detail=all carries current_version; the plain state does not
      const r = await fetch("/update/Firmware?detail=all&_=" + Date.now(), { cache: "no-store", signal: ctl.signal });
      if (r.ok && uid) {
        const j = await r.json();
        onState(Object.assign({ id: uid }, j));
        const st = String(j.state || "").toUpperCase();
        // The firmware row shows the result; only shout when there is something to
        // do. The device offers any different version, an older one included.
        // Still the other feed's offer: this feed didn't answer
        if (offChannel(j)) toast("Could not reach the update server. Try again in a minute.");
        else if (st.includes("AVAILABLE")) { if (isNewer(j.value, j.current_version) !== false) toast("Update available: v" + j.value); }
        else if (st.includes("INSTALLING")) { /* the install is running; nothing to say */ }
        else if (!st.includes("NO UPDATE")) toast("Could not reach the update server. Try again in a minute.");
      } else if (uid) {
        renderUpdate(ents[uid]);
        toast("Could not read the update status");
      }
    } catch (_) {
      if (uid) renderUpdate(ents[uid]);
      toast("Device did not respond");
    }
    clearTimeout(timer);
    fwChecking = false;
    btn.textContent = label;
    btn.disabled = false;
  };

  // State events carry the update state but not current_version; fetch the
  // full detail whenever the state changes so the box shows the running version.
  let fwDetailInflight = false;
  const refreshFirmwareDetail = async (id) => {
    if (fwDetailInflight) return;
    fwDetailInflight = true;
    try {
      const r = await fetch("/update/Firmware?detail=all&_=" + Date.now(), { cache: "no-store" });
      if (r.ok) {
        const j = await r.json();
        ents[id] = Object.assign(ents[id] || {}, j, { id });
        renderUpdate(ents[id]);
      }
    } catch (_) {}
    fwDetailInflight = false;
  };

  // true if a is newer than b, false if older, null if either is unreadable.
  // As in the firmware (auto_update.h), betas ("2026.10.1-beta.812") order by
  // their build number and come before the release they lead up to.
  const isNewer = (a, b) => {
    const parse = (v) => {
      const [base, beta] = String(v || "").replace(/^v/, "").split("-beta.");
      const p = base.split(".").map((n) => parseInt(n, 10));
      const build = beta === undefined ? Infinity : parseInt(beta, 10);
      if (p.length < 3 || p.some(isNaN) || isNaN(build)) return null;
      return [p[0], p[1], p[2], p[3] || 0, build];
    };
    const pa = parse(a), pb = parse(b);
    if (!pa || !pb) return null;
    for (let i = 0; i < 5; i++) if (pa[i] !== pb[i]) return pa[i] > pb[i];
    return false;
  };

  // ---- firmware update -----------------------------------------------------
  // The manifest carries a one-line summary; the release on GitHub has the
  // real bullet list. Fetch that from the browser and fall back to the summary.
  const notesCache = {};
  const bulletsFrom = (text) => String(text || "").split(/\r?\n/).filter((l) => l.startsWith("- ")).map((l) => l.slice(2).trim());
  const renderNotes = (host, tag, summary) => {
    const list = el("ul", "notes");
    host.appendChild(list);
    const fill = (items) => {
      list.innerHTML = "";
      items.forEach((t) => list.appendChild(el("li", null, t)));
    };
    // Summary first so something shows right away; the manifest joins the bullets with " | ".
    const quick = String(summary || "").split(" | ").map((t) => t.trim()).filter(Boolean);
    if (quick.length) fill(quick);
    if (!tag) return;
    if (notesCache[tag]) { fill(notesCache[tag]); return; }
    fetch("https://api.github.com/repos/" + REPO + "/releases/tags/" + encodeURIComponent(tag), { headers: { Accept: "application/vnd.github+json" } })
      .then((r) => (r.ok ? r.json() : null))
      .then((j) => {
        const items = j ? bulletsFrom(j.body) : [];
        if (items.length) { notesCache[tag] = items; fill(items); }
      })
      .catch(() => {});
  };
  // A release has its own section on the site's changelog, in owner words; a
  // beta has none, so it keeps the manifest's link to its commit, and only
  // an https one, since any other kind of address could run script on a tap.
  const notesLink = (u) => {
    if (/^\d+(\.\d+)+$/.test(String(u.value || ""))) return SITE_URL + "/changelog/#v" + u.value;
    const url = String(u.release_url || "");
    return /^https:\/\//i.test(url) ? url : "";
  };
  let installing = false;
  let fwMissed = "";  // the version whose install just failed
  let fwChecking = false;  // Check for updates is waiting for the panel's answer
  // What the firmware box reads from the state document, and what it last drew with.
  const fwInputs = () => JSON.stringify(S ? [S.update_failed || "", !!S.autoupd, !!S.beta] : null);
  // Follow beta just changed; the other feed's offer remains
  const offChannel = (u) => !!S && S.beta !== undefined && !!u.value && /-beta\.\d+$/.test(String(u.value)) !== !!S.beta;
  let fwDrawn = fwInputs();
  // Folded Device card's peek shows alerts, not contents
  let fwNote = "";
  const renderDevicePeek = () => {
    const note = fwNote || (S && S.wifi && S.wifi.weak ? "Weak signal" : "");
    const peek = $("#devicePeek");
    peek.textContent = note || "Updates, Wi-Fi, diagnostics";
    peek.classList.toggle("alert", !!note);
  };
  // The bar at the top of the page; Later hides one version
  const showUpdBar = (text, buttons) => {
    $("#updText").textContent = text;
    $("#updBtns").hidden = !buttons;
    $("#updBar").hidden = false;
  };
  const updLater = () => { try { return localStorage.getItem("gd.updLater") || ""; } catch (_) { return ""; } };
  const renderUpdate = (u) => {
    const box = $("#fw");
    box.hidden = false;
    $("#updBar").hidden = true;
    fwNote = "";
    const cur = u.current_version ? "v" + u.current_version : "";
    const latest = u.value ? "v" + u.value : "";
    const st = String(u.state || "").toUpperCase();
    const btn = $("#fwInstall");
    const sub = $("#fwSub");
    btn.hidden = true;
    fwDrawn = fwInputs();
    const stale = !st.includes("INSTALLING") && !installing && offChannel(u);
    if (st.includes("INSTALLING") || installing) {
      fwNote = "Installing " + (latest || "update");
      $("#fwText").textContent = fwNote;
      showUpdBar(fwNote + ". Keep the panel powered.", false);
      sub.textContent = "Keep the panel powered. It reboots when done and this page reconnects.";
    } else if (stale) {
      $("#fwText").textContent = "Checking for the latest " + (S.beta ? "beta" : "release");
      sub.textContent = "Install comes back once the panel has read it.";
    } else if (st.includes("AVAILABLE") && isNewer(u.value, u.current_version) === false) {
      // The device offers any different version; a lower one is a downgrade.
      // Only the beta feeds carry "-beta.<build>" versions (scripts/beta_version.sh),
      // so the version on offer names the feed it came from, whatever the
      // Follow beta switch says right now.
      const chan = /-beta\.\d+$/.test(String(u.value || "")) ? "beta" : "release";
      $("#fwText").textContent = "You're ahead of the latest " + chan + ", " + cur;
      sub.textContent = "The newest " + chan + " is " + latest + ". Nothing to install.";
    } else if (st.includes("AVAILABLE")) {
      // The panel rolled back from this very version (a crash in its first
      // minute); it won't install it on its own again, but Install still tries.
      const failed = !!(S && S.update_failed && S.update_failed === u.value);
      const missed = !failed && fwMissed !== "" && fwMissed === String(u.value || "");
      if (failed) {
        fwNote = "Update didn't take";
        $("#fwText").textContent = "The update to " + latest + " didn't take and the panel went back to " + (cur || "its old version");
        sub.textContent = "Install tries it again." + (S.autoupd ? " It won't install this one on its own." : "");
      } else if (missed) {
        fwNote = "Update didn't install";
        $("#fwText").textContent = "The update to " + latest + " didn't install";
        sub.textContent = (cur ? "The panel is still on " + cur + ". " : "") + "Install tries again.";
      } else {
        fwNote = "Update available: " + latest;
        $("#fwText").textContent = fwNote;
        sub.textContent = (cur ? "You have " + cur + "." : "") + (S && S.autoupd ? " It installs on its own between 3 and 5 AM." : "");
      }
      renderNotes(sub, latest, u.summary);
      btn.hidden = false;
      // Wait for the running version: the offer may be older
      if (failed || missed || isNewer(u.value, u.current_version)) {
        openUnlessChosen("deviceCard");
        if (updLater() !== String(u.value || "")) {
          showUpdBar(fwNote + (!failed && !missed && S && S.autoupd ? ". It installs on its own between 3 and 5 AM." : ""), true);
          $("#updInstall").onclick = () => btn.click();
          $("#updLater").onclick = () => {
            $("#updBar").hidden = true;
            try { localStorage.setItem("gd.updLater", String(u.value || "")); } catch (_) {}
          };
        }
      }
      btn.onclick = async () => {
        const ask = failed ? "Try " + latest + " again? It didn't take last time. The panel will reboot." : "Install " + latest + " now? The panel will reboot.";
        if (!confirm(ask)) return;
        installing = true;
        fwMissed = "";
        renderUpdate(u);
        // Only an install the panel took is waited out; a failed post has said so.
        if (!(await post(u.id, "install"))) {
          installing = false;
          renderUpdate(u);
          return;
        }
        toast("Installing " + latest);
        waitForReboot(u.current_version, "Installing " + latest + ". This page reloads when the panel is back.", String(u.value || ""));
      };
    } else if (st.includes("NO UPDATE")) {
      $("#fwText").textContent = "You're up to date, " + cur;
      sub.textContent = "";
    } else {
      $("#fwText").textContent = "Firmware " + cur;
      sub.textContent = "Not checked yet. It checks a few seconds after the clock syncs, or tap Check for updates.";
    }
    const notesUrl = notesLink(u);
    if (notesUrl && !st.includes("INSTALLING") && !stale) {
      const a = el("a", null, "Release notes");
      a.href = notesUrl;
      a.target = "_blank";
      a.rel = "noopener";
      sub.appendChild(document.createTextNode(sub.textContent ? " " : ""));
      sub.appendChild(a);
    }
    renderDevicePeek();
  };

  // ---- saved Wi-Fi networks ---------------------------------------------
  // GET /gameday/wifi lists the networks the panel remembers, names only, in
  // the order it tries them. Firmware without the list answers 404 and the
  // section stays hidden.
  const renderNetworks = (j) => {
    const nets = j.networks || [];
    const list = $("#nets");
    list.innerHTML = "";
    nets.forEach((n, i) => {
      const row = el("div", "ctl");
      const label = el("label", null, n.ssid);
      if (n.connected) label.appendChild(el("small", null, "Connected"));
      else if (i === 0) label.appendChild(el("small", null, "Tried first"));
      row.appendChild(label);
      if (i > 0) {
        const up = el("button", "btn", "Move up");
        up.setAttribute("aria-label", "Move " + n.ssid + " up");
        up.onclick = async () => {
          up.disabled = true;
          let ok = false;
          try { ok = (await fetch("/gameday/wifi?up=" + encodeURIComponent(n.ssid), { method: "POST" })).ok; } catch (_) {}
          if (!ok) toast("Could not move " + n.ssid);
          loadNetworks();
        };
        row.appendChild(up);
      }
      const b = el("button", "btn danger", "Forget");
      b.onclick = async () => {
        if (!confirm("Forget " + n.ssid + "?")) return;
        b.disabled = true;
        try {
          const r = await fetch("/gameday/wifi?forget=" + encodeURIComponent(n.ssid), { method: "POST" });
          // A forgotten network the panel is on stays connected only until
          // that connection drops or the panel restarts; the last saved one
          // stays in ESPHome's own slot, so the panel joins it again.
          const after = !n.connected ? ""
            : nets.length === 1 ? "; the panel keeps using it and saves it again when it reconnects"
            : "; it stays connected until this connection drops or the panel restarts";
          toast(r.ok ? "Forgot " + n.ssid + after : "Could not forget " + n.ssid);
        } catch (_) {
          toast("Could not forget " + n.ssid);
        }
        loadNetworks();
      };
      row.appendChild(b);
      list.appendChild(row);
    });
    $("#netsEmpty").hidden = nets.length > 0;
    $("#netRoom").textContent = nets.length >= j.max
      ? "All " + j.max + " places are taken. Forget one to add another, or enter a saved name to change its password."
      : "It goes to the end of the list. Enter a saved name to change its password. Leave the password empty for an open network.";
    $("#netsCard").hidden = false;
  };
  // The password goes in the request body, so no address or log holds it, and
  // the panel never sends one back.
  const netMsg = (t) => { $("#netMsg").textContent = t; $("#netMsg").hidden = !t; };
  const NET_ERRORS = {
    name: "A Wi-Fi name is 1 to 32 characters.",
    password: "A Wi-Fi password is 8 to 63 characters.",
    saved: "That network is already saved. Enter its password to change it.",
    full: "The list is full. Forget a network first.",
  };
  const netShow = (on) => {
    $("#netPass").type = on ? "text" : "password";
    $("#netShow").textContent = on ? "Hide" : "Show";
    $("#netShow").setAttribute("aria-pressed", String(on));
  };
  $("#colorTest").onclick = async () => {
    if (await doAction("colors")) toast("Color test is on the panel for a minute");
  };
  $("#netShow").onclick = () => netShow($("#netPass").type === "password");
  $("#netForm").onsubmit = async (e) => {
    e.preventDefault();
    const name = $("#netName").value.trim();
    const pass = $("#netPass").value;
    if (!name) { netMsg("Enter the Wi-Fi name."); return; }
    netMsg("");
    $("#netAdd").disabled = true;
    try {
      const r = await fetch("/gameday/wifi", { method: "POST", body: new URLSearchParams({ add: name, password: pass }) });
      const j = await r.json().catch(() => ({}));
      if (r.ok) {
        $("#netName").value = $("#netPass").value = "";
        netShow(false);
        toast(j.updated ? "Saved the new password for " + name : "Added " + name);
        loadNetworks();
      } else {
        netMsg(NET_ERRORS[j.error] || "Could not save " + name + ".");
      }
    } catch (_) {
      netMsg("Could not reach the panel.");
    }
    $("#netAdd").disabled = false;
  };
  const loadNetworks = async () => {
    try {
      const r = await fetch("/gameday/wifi?_=" + Date.now(), { cache: "no-store" });
      if (!r.ok) { $("#netsCard").hidden = true; return; }
      renderNetworks(await r.json());
    } catch (_) {
      $("#netsCard").hidden = true;
    }
  };

  // ---- event stream ------------------------------------------------------
  const onState = (e) => {
    ents[e.id] = Object.assign(ents[e.id] || {}, e);
    if (e.name) byName[e.name] = e.id;
    const name = ents[e.id].name;
    const def = controlDefs.find((d) => d.name === name);
    if (def) {
      if (!built[e.id]) built[e.id] = buildControl(def, ents[e.id]);
      built[e.id].update(ents[e.id]);
    }
    switch (name) {
      case "Firmware": renderUpdate(ents[e.id]); refreshFirmwareDetail(e.id); break;
      case "IP": $("#ip").textContent = e.value || ""; break;
      case "RSSI": if (!(S && (S.wifi || healthOf()))) $("#rssi").textContent = e.value ? e.value + " dBm" : ""; break;
      case "Free Heap (PSRAM)": if (!healthOf()) $("#psram").textContent = e.value ? Math.round(e.value) + " KiB" : ""; break;
    }
  };

  // One stream, reopened by the page, never the browser
  let es = null;
  let streamAt = 0;   // when it was opened
  let heardAt = 0;    // its last event
  let retryMs = 0;    // the last wait before reopening
  let retryTimer = 0;
  // The panel marks its streams in use each second
  const RETRY_FIRST = 2000;
  const RETRY_MAX = 60000;
  // The panel pings every 10 s
  const SILENT_MS = 35000;
  const closeStream = () => {
    clearTimeout(retryTimer);
    if (es) es.close();
    es = null;
    setConn(false);
  };
  const heard = () => {
    heardAt = Date.now();
    setConn(true);
    answered();
  };
  // Each new stream makes the panel resend every entity
  const connect = () => {
    if (stopped) return;
    closeStream();
    streamAt = heardAt = Date.now();
    es = new EventSource("/events");
    es.addEventListener("ping", (ev) => {
      heard();
      if (!ev.data) return;
      try {
        const p = JSON.parse(ev.data);
        if (p.title) $("#devname").textContent = p.title.replace("Apollo Automation Pulse", "Display");
        if (p.comment) $("#ver").textContent = p.comment;
      } catch (_) {}
    });
    es.addEventListener("state", (ev) => {
      heard();
      try { onState(JSON.parse(ev.data)); } catch (_) {}
    });
    es.onopen = () => { heard(); fetchState(); };
    // A dropped stream is often only a phone waking up; ask the panel before
    // saying it's gone.
    es.onerror = () => { streamLost(); fetchState(); };
  };
  const reopenAfter = (ms) => {
    clearTimeout(retryTimer);
    // A hidden page reopens once it's shown
    retryTimer = setTimeout(() => { if (!document.hidden) connect(); }, ms);
  };
  // Closed, reopened after 2 s, doubling to 60 s
  const streamLost = () => {
    // Only a stream heard for a minute starts over
    if (heardAt - streamAt >= RETRY_MAX) retryMs = 0;
    retryMs = Math.min(retryMs * 2 || RETRY_FIRST, RETRY_MAX);
    closeStream();
    reopenAfter(retryMs);
  };
  // Reopens now, but never twice within RETRY_FIRST
  const reopenNow = () => {
    if (restart || document.hidden) return;
    const wait = streamAt + RETRY_FIRST - Date.now();
    if (wait <= 0) connect();
    else if (!es) reopenAfter(wait);
  };
  // A state read answered, so the panel is there
  const streamCheck = (wasDown) => {
    if (wasDown) reopenNow();
    else if (es && Date.now() - heardAt > SILENT_MS) streamLost();
  };
  // A phone waking up gets its stream back at once
  const wake = () => {
    if (document.hidden) return;
    fetchState();
    if (!connected || Date.now() - heardAt > SILENT_MS) reopenNow();
  };
  document.addEventListener("visibilitychange", wake);
  window.addEventListener("online", wake);
  // The back/forward cache drops the stream
  window.addEventListener("pageshow", (ev) => { if (ev.persisted) { closeStream(); wake(); } });
  connect();
  fetchState();
  loadNetworks();
  const pollTimer = setInterval(fetchState, 15000);
})();
