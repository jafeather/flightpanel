// node flighty/test.js
const assert = require('assert'), fs = require('fs'), path = require('path'), vm = require('vm');

const now = new Date('2026-12-30T12:00:00Z');
const event = (title, startH, endH, allDay = false, notes = 'Booking code SECRET') => ({
  getTitle: () => title,
  getStartTime: () => new Date(now.getTime() + startH * 3600000),
  getEndTime: () => new Date(now.getTime() + endH * 3600000),
  isAllDayEvent: () => allDay,
  getDescription: () => notes,
});
let events = [], named = true;
const calendar = {
  getName: () => 'Flighty',
  getEvents: (from, to) => events.filter((e) => e.getEndTime() > from && e.getStartTime() < to),
};
const logged = [];
const box = vm.createContext({
  console: { log: (s) => logged.push(s) },
  CalendarApp: { getCalendarsByName: (n) => (named && n === 'Flighty' ? [calendar] : []), getAllCalendars: () => [calendar] },
  ContentService: { MimeType: { JSON: 'json' }, createTextOutput: (t) => ({ text: t, setMimeType() { return this; } }) },
});
vm.runInContext(fs.readFileSync(path.join(__dirname, 'Code.gs'), 'utf8'), box);
const get = () => JSON.parse(JSON.stringify(box.flightsNow(now)));
const read = (t) => { const r = box.readTitle(t); return r && r.name + '/' + r.number; };

for (const [title, want] of [
  ['Sam: ✈ DUB\u200B→\u200BBCN • VY\u00A08721', 'Sam/VY8721'],
  ['✈\uFE0F ATL→SEA • DL 1234', '/DL1234'],
  ['ATL→SEA • DL 1234', '/DL1234'],
  ['Alexandria Smith: ✈ JFK→LAX • B6 123', 'Alexandria/B6123'],
  ['Zoë: ✈ LHR→JFK • BA 117', 'Zoë/BA117'],
  ['Bob😀: ✈ LHR→JFK • BA 117', 'Bob/BA117'],
  ['DL 1234 ATL-SEA', '/DL1234'],
  ["Sam's flight: DL1234", 'Sam\'s/DL1234'],
  ['Dinner at 7:30', null],
  ['Dentist', null],
  ['Call Mom: 555 1234', null],
  ['', null],
]) assert.strictEqual(read(title), want, title);

events = [
  event('Sam: ✈ SEA→ATL • DL 5', 5, 9),
  event('Sam: ✈ ATL→SEA • DL 1234', -2, 3),
  event('Sam: ✈ ATL→SEA • DL 9', -20, -15),
  event('Sam: ✈ ATL→SEA • DL 10', 60, 65),
  event('Cancelled: ✈ ATL→SEA • DL 11', 1, 5),
  event('Sam: ✈ ATL→SEA • DL 12', 1, 25, true),
  event('Layover hotel', 3, 5),
];
const out = get();
assert.deepStrictEqual(out.flights.map((f) => f.flight), ['DL1234', 'DL5']);
assert.deepStrictEqual(out.flights[0], { name: 'Sam', flight: 'DL1234', from: 'ATL', to: 'SEA', dep: now / 1000 - 7200, arr: now / 1000 + 10800 });
assert.strictEqual(out.unread, 1);
assert(!JSON.stringify(get()).includes('SECRET'));
box.check();
assert(logged.some((l) => l.includes('Layover hotel') && l.includes('NOT read')) && !logged.join().includes('SECRET'));
named = false;
assert.deepStrictEqual(get(), { error: 'calendar', flights: [] });
// Notes as Flighty writes them, for a title without the number
const notes = 'American\u00A0Airlines 4321\nPhiladelphia to Ithaca\n↗ 2:15 PM EST\n↘ 3:20 PM EST\nBooking code SECRET';
named = true;
events = [event('Sam: ✈ PHL→ITH', 1, 3, false, notes), event('Flight to ITH', 5, 6, false, notes.replace(/\n/g, '<br>'))];
assert.deepStrictEqual(get().flights.map((f) => [f.name, f.flight, f.from, f.to]), [['Sam', 'AA4321', 'PHL', 'ITH'], ['', 'AA4321', '', '']]);
assert(!JSON.stringify(get()).includes('SECRET'));
events = Array.from({ length: 30 }, (_, i) => event('✈ ATL→SEA • DL ' + (i + 1), i, i + 1));
named = true;
assert.strictEqual(get().flights.length, 12);
assert(Array.isArray(JSON.parse(box.doGet().text).flights));
console.log('ok');
