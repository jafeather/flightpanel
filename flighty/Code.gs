// Gives the flight panel the flights in a Flighty calendar.
// Setup: README.md beside this file.

// The calendar Flighty writes to, by its name.
const CALENDAR = 'Flighty';

const HOURS_BACK = 8;
const HOURS_AHEAD = 48;
const MAX_FLIGHTS = 12;

function doGet() {
  return ContentService.createTextOutput(JSON.stringify(flightsNow(new Date())))
    .setMimeType(ContentService.MimeType.JSON);
}

// Run this one by hand: the log shows how each event was read.
function check() {
  const now = new Date();
  const calendar = findCalendar();
  if (!calendar) {
    console.log('No calendar is named "' + CALENDAR + '". Yours are: ' +
      CalendarApp.getAllCalendars().map((c) => c.getName()).join(', '));
    return;
  }
  const events = calendar.getEvents(new Date(now.getTime() - 30 * 86400000), new Date(now.getTime() + 60 * 86400000));
  console.log(events.length + ' events from 30 days ago to 60 days ahead');
  for (const event of events) {
    const flight = event.isAllDayEvent() ? null : readEvent(event);
    console.log(event.getStartTime().toISOString() + '  "' + event.getTitle() + '"  ' +
      (flight ? 'read as ' + (flight.name || '(no name)') + ', ' + flight.number + ' ' + flight.from + '-' + flight.to : 'NOT read as a flight'));
  }
  console.log('The panel gets: ' + JSON.stringify(flightsNow(now)));
}

function findCalendar() {
  return CalendarApp.getCalendarsByName(CALENDAR)[0] || null;
}

// Only names, flight numbers, airports and times leave the calendar.
function flightsNow(now) {
  const calendar = findCalendar();
  if (!calendar) return { error: 'calendar', flights: [] };
  const from = new Date(now.getTime() - HOURS_BACK * 3600000);
  const flights = [];
  let unread = 0;
  for (const event of calendar.getEvents(from, new Date(now.getTime() + HOURS_AHEAD * 3600000))) {
    if (event.isAllDayEvent() || isCancelled(event.getTitle())) continue;
    const flight = readEvent(event);
    if (!flight) {
      unread++;
      continue;
    }
    flights.push({
      name: flight.name,
      flight: flight.number,
      from: flight.from,
      to: flight.to,
      dep: Math.floor(event.getStartTime().getTime() / 1000),
      arr: Math.floor(event.getEndTime().getTime() / 1000),
    });
  }
  flights.sort((a, b) => a.dep - b.dep);
  return { flights: flights.slice(0, MAX_FLIGHTS), unread: unread };
}

function isCancelled(title) {
  return /\bcancel/i.test(title);
}

// The title, else the notes' first line: "American Airlines 4321"
function readEvent(event) {
  const title = clean(event.getTitle());
  const flight = readTitle(title);
  if (flight) return flight;
  const number = numberInWords(clean(event.getDescription().replace(/<[^>]*>/g, '\n')).split(/\s*\n\s*/)[0]);
  return number ? Object.assign(readRoute(title), { name: readName(title), number: number }) : null;
}

function clean(text) {
  return text
    .replace(/[\u200B-\u200F\u2060\uFE0E\uFE0F\uFEFF]/g, '')
    .replace(/[\u00A0\u2000-\u200A\u202F]/g, ' ')
    .trim();
}

const AIRLINES = {
  'american airlines': 'AA', 'delta air lines': 'DL', 'united airlines': 'UA', 'southwest airlines': 'WN',
  'alaska airlines': 'AS', 'jetblue airways': 'B6', 'jetblue': 'B6', 'spirit airlines': 'NK', 'frontier airlines': 'F9',
  'allegiant air': 'G4', 'hawaiian airlines': 'HA', 'breeze airways': 'MX', 'air canada': 'AC', 'westjet': 'WS',
  'british airways': 'BA', 'lufthansa': 'LH', 'air france': 'AF', 'klm': 'KL', 'fedex': 'FX', 'ups airlines': '5X',
};

function numberInWords(line) {
  const found = /^(.+?) (\d{1,4})$/.exec(line);
  const code = found && AIRLINES[found[1].toLowerCase()];
  return code ? code + found[2] : null;
}

const ROUTE = /\b([A-Z]{3})\s*(?:→|➝|➔|✈|->|–|—|-|to)\s*([A-Z]{3})\b/;

function readRoute(text) {
  const route = ROUTE.exec(text);
  return { from: route ? route[1] : '', to: route ? route[2] : '' };
}

function readName(text) {
  const label = /^([^:✈•→]+):/.exec(text);
  return label ? shortName(label[1]) : '';
}

// "Sam: ✈ DUB→BCN • VY 8721" as Sam, VY8721, DUB, BCN
function readTitle(title) {
  const text = clean(title);
  const route = ROUTE.exec(text);
  // The number after the route, else anywhere
  const number = (route && findNumber(text.slice(route.index + route[0].length))) || findNumber(text);
  return number ? Object.assign(readRoute(text), { name: readName(text), number: number }) : null;
}

function findNumber(text) {
  const found = /(?:^|[^A-Za-z0-9])([A-Z][A-Z0-9]|[0-9][A-Z]|[A-Z]{3}) ?([0-9]{1,4}[A-Z]?)(?![A-Za-z0-9:])/.exec(text);
  return found ? found[1] + found[2] : null;
}

// The first name, in letters the panel has, 11 at most
function shortName(label) {
  const first = label.trim().split(/\s+/)[0] || '';
  return Array.from(first.normalize('NFC'))
    .filter((c) => /[\x21-\x7E\u00A1-\u00FF]/.test(c) && c !== ',' && c !== ';')
    .slice(0, 11)
    .join('');
}
