<p align="center"><img src="docs/logo.png" width="180" alt="World Season Awards"></p>

# World Season Awards

Season awards for the Master League of **SP Football Life 2027**, from real results in every league of the world. By **dethbach**. Free and open source.


![The winner](docs/winner.png)

| | |
|---|---|
| **Home** <br> ![Home](docs/home.png) | **Awards race** <br> ![Awards race](docs/awards_race.png) |
| **My Club** <br> ![My Club](docs/my_club.png) | **Race to the nominees** <br> ![Race to the nominees](docs/nominee_race.png) |
| **The nominees are out** <br> ![Nominees pop-up](docs/pop_up_nominees.png) | **The 30 nominees** <br> ![The 30 nominees](docs/nominees.png) |
| **The envelope** <br> ![Closed envelope](docs/winner_envelope_close.png) | **Opening it** <br> ![Open envelope](docs/winner_envelope_open.png) |




## What you get
- **Inside the game:** no Alt+Tab and no extra program, it opens with Ctrl+F7 or L3 + R3
- **World Player of the Season:** 30 nominees, then a ceremony with an envelope
- **Seven more awards:** Golden Boot, Top Assists, Best Young Player, Goalkeeper, Defender, Midfielder and Defensive Midfielder
- **Team of the Matchday** of your league
- **My Club:** the best of your club every season, and the records to beat
- **History** of all your seasons
- Works for clubs in Europe and for January to December leagues such as MLS, Brazil or Japan

It only **reads** the game. Your save and your players are never changed.

**Tested with:** SP Football Life 2027, version 27.1.2, and Sider 7.3.3

## Install
1. Make a copy of `SiderAddons\sider.ini`, just in case.
2. Download the zip from [Releases](../../releases) and close the game.
3. Copy the folder `SiderAddons` into your `SP Football Life 2027` folder.
4. Add this line to `SiderAddons\sider.ini`, **above** the line with `common\stadiums.lua`:
   ```
   lua.module = "SeasonAwards.lua"
   ```
5. Load a Master League and press **Ctrl+F7**, or **L3 + R3** on a controller.

**Update:** close the game and copy the new files over the old ones. Keep the folder `seasonawards`, your awards history is in it.

**Remove:** delete that line from `sider.ini`, or put your copy back. Your career continues as before.

More about seasons, points and questions: [docs/README_player.txt](docs/README_player.txt)

## For developers
Players don't need this: the download already contains everything.

`SeasonAwards.lua` is plain text and needs no building. The window (`seasonawards_ui.dll`) is made from `src/seasonawards_ui.cpp`. With Python and Bash (on Windows, for example Git Bash):
```
pip install ziglang
bash src/build.sh
```

## Credits
- Idea, direction and testing: dethbach
- Code written with Claude (AI). Logo and trophies made with AI, directed by dethbach
- [Dear ImGui](https://github.com/ocornut/imgui) by Omar Cornut, [stb_image](https://github.com/nothings/stb) by Sean Barrett
- Sider by juce, Football Life by SmokePatch

Shared with the kind permission of SmokePatch. A fan project, not made or supported by SmokePatch or Konami. MIT License.
