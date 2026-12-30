# Flighty calendar script

Reads the flights in a Google calendar that Flighty writes to, and gives the panel each one's name, flight
number, airports and times. Nothing else leaves the calendar: of the notes, the script uses only the first line
("American Airlines 4321"), and only when the title has no flight number. Seats and confirmation codes stay put.

## Set up

1. On the iPhone that has Flighty, add a calendar named `Flighty` to a Google account, and check it shows in
   Apple Calendar. A calendar for this alone keeps other events out.
2. In Flighty's settings, turn on calendar export to that calendar, with friends' flights.
3. Signed in to the same Google account, open <https://script.google.com> and make a new project.
4. Replace what's in `Code.gs` with this folder's [`Code.gs`](Code.gs).
5. In Project Settings, turn on "Show appsscript.json manifest file in editor", and replace that file with this
   folder's [`appsscript.json`](appsscript.json). It limits the script to reading calendars.
6. Pick `check` beside Run, press Run and allow it. Google warns that it hasn't verified the app, because it's
   your own: Advanced, then Go to the project. The log lists each event and how it was read.
7. Deploy, New deployment, type Web app: execute as **Me**, access **Anyone**. Copy the address ending in `/exec`.
8. On the panel's settings page, open Followed flights, paste the address under Flighty calendar and press
   Connect.

Anyone with that address can see the names, flight numbers and times, so keep it private and out of this
repository. Deploy, Manage deployments, Archive turns it off.

After a change to the script, use Manage deployments, Edit, New version: a new deployment gets a new address.

## How it works

- The panel reads the script every 10 minutes, for flights from 8 hours ago to 48 hours ahead, 12 at most.
- Titles are read as `Sam: ✈ DUB→BCN • VY 8721`. That form is from
  [flighty-wall](https://github.com/butlerx/flighty-wall)'s notes and hasn't been checked against a title of
  ours. Events without a flight number are counted and skipped.
- Regional flights broadcast the partner's code: AA4321 may fly as PDT4321. The panel looks under the airline's own
  code, then its partners'. SkyWest and Republic fly for several airlines, so those need a listed route that
  matches the calendar's airports.

Test: `node flighty/test.js`
