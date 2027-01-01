<p align="center"><img src="docs/logo.png" width="180" alt="World Season Awards"></p>

# World Season Awards

Season awards for the Master League of **SP Football Life 2027**, from real results in every league of the world. By **dethbach**. Free and open source.

<!-- Screenshots: put the pictures into docs/ and remove these comment marks
![The winner](docs/winner.png)
![Home](docs/home.png)
![My Club](docs/myclub.png)
-->

## What you get
- **World Player of the Season:** 30 nominees, then a ceremony with an envelope
- **Seven more awards:** Golden Boot, Top Assists, Best Young Player, Goalkeeper, Defender, Midfielder and Defensive Midfielder
- **Team of the Matchday** of your league
- **My Club:** the best of your club every season, and the records to beat
- **History** of all your seasons
- Works for clubs in Europe and for January to December leagues such as MLS, Brazil or Japan

It only **reads** the game. Your save and your players are never changed.

## Install
1. Download the zip from [Releases](../../releases) and close the game.
2. Copy the folder `SiderAddons` into your `SP Football Life 2027` folder.
3. Add this line to `SiderAddons\sider.ini`, **above** the line with `common\stadiums.lua`:
   ```
   lua.module = "SeasonAwards.lua"
   ```
4. Load a Master League and press **Ctrl+F7**, or **L3 + R3** on a controller.

More about seasons, points and questions: [docs/README_player.txt](docs/README_player.txt)

## Build the window yourself
`SeasonAwards.lua` needs no building. The window is one C++ file:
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
