WORLD SEASON AWARDS 1.3.2
for SP Football Life 2027 - by dethbach - free and open source

The awards your Master League never had. Real results, from every league in the world:
World Player of the Season with 30 nominees and a ceremony, Golden Boot, Top Assists,
Best Young Player, Goalkeeper, Defender, Midfielder and Defensive Midfielder,
Team of the Matchday, My Club records and the history of your career.

It only reads the game. Your save and your players are never changed.


INSTALL
1. Close the game. Make a copy of SiderAddons\sider.ini, just in case.
2. Copy the folder "SiderAddons" from this zip into your "SP Football Life 2027" folder.
   It only adds new files.
3. Open SiderAddons\sider.ini with Notepad and add this line ABOVE the line with common\stadiums.lua:

       lua.module = "SeasonAwards.lua"

4. Start the game with Sider, as always, and load a Master League.
   The first time after loading it reads your career for about 10 to 25 seconds.

UPDATE: close the game and copy the new files over the old ones. sider.ini stays as it is.
Do not delete the folder "seasonawards": the history of your awards is in it.
REMOVE: take the line out of sider.ini, and delete SeasonAwards.lua and the folder seasonawards.


NEW IN 1.3.2
The game no longer freezes when our page in the Sider overlay is opened before a career is loaded.


CONTROLS
Ctrl+F7                open and close the window
L3 + R3 (controller)   open the window, in the Master League menu
R3      (controller)   close the window or a message


WHEN ARE THE AWARDS?
It depends on the league of your club.

Clubs in Europe
  Counts:    1 July to 30 June
  Nominees:  around February
  Ceremony:  May or June, after your last match

MLS, South America, Japan, China, Saudi Arabia
  Counts:    1 January to 31 December
  Nominees:  after your first league match in October
  Ceremony:  November or December, after your last match

Players from every league are counted over the same 12 months.


HOW ARE THE POINTS MADE?
World Player and Best Young Player: goal 4, assist 3, performance (how much a player stands out in
each match) and trophies, up to 30 points each. Leagues with more than 38 matches count a little
less per match, so more matches are no advantage.
Golden Boot and Top Assists: real goals and assists in all competitions.
The other awards: point at "How is this scored?" in the window.


QUESTIONS
Can I add it to a running career?
  Yes. All matches the game still remembers are counted, also the ones from before. If you install it
  in the second half of a season, players from other continents can miss a part of that first season.
  From the next season on everything is complete. Past seasons can not be added.

Do I have to do anything during the season?
  No. Only keep it switched on and look into the Master League menu now and then, above all around
  1 July and New Year: the game deletes old matches then, and the mod saves them for the awards.

I changed clubs. Is everything gone?
  No. The history stays. My Club keeps its own records for every club. If you move from Europe to a
  January-December league in summer, January to June counts for both seasons that year.

Why has a player no photo?
  The game has no photo of him, or another player uses his place (regens).

My virus scanner complains.
  The window is a small DLL that draws inside the game, and some scanners do not like that.
  The full source code is public, so everybody can check it or build it.

Something is wrong. What do you need?
  SiderAddons\seasonawards.txt and SiderAddons\modules\seasonawards\seasonawards_ui.log, and what you
  did just before.


CREDITS
Idea, direction and testing: dethbach
Code: written with Claude (AI). Logo and trophies: made with AI, directed by dethbach
Dear ImGui by Omar Cornut (MIT), stb_image by Sean Barrett (MIT / public domain)
Sider by juce. Football Life by SmokePatch.

Shared with the kind permission of SmokePatch. A fan project, not made or supported by SmokePatch or Konami.
