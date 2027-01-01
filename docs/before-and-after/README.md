![Noctalia, wide awake. Every machine by its name. Any size, any color, one click. And windows you can pick up.](images/00-hero.webp)

# Before and after

On the left, the official [Noctalia](https://github.com/noctalia-dev/noctalia) 5.8. Not as it comes, that would be too easy: **set up to look as much like the right side as its own settings allow**. And they allow a lot. The floating cards, the icons grouped by workspace, the colors from the wallpaper: all of that is plain Noctalia, and you don't need this fork for it.

On the right, what's left when the settings run out.

**[I want it →](#stay-up-late)**

---

## 1. You run a few virtual machines

They get a card of their own, with their names on it. You choose which windows go there by app and title, so it works for anything, not only machines. A **+** at the end lists the machines that aren't open, and starts the one you pick.

![Before: three identical icons. 1: We're your three machines. Which one is Ubuntu? 2: Hover each of us to find out. After: Windows 11, Ubuntu and Home server in a card. 1: Every machine, by its name. 2: One click, and you're in. 3: Our own card, away from your other windows.](images/01-machines.webp)

## 2. You want a window somewhere else

Drag its icon. The others make room as you pass, and the window goes where you let go. You never leave the workspace you're on. Two screens? Carry it over to the taskbar of the other one. Whole workspaces move the same way: drag the name or the number.

![Before: 1: Drag me? I won't budge. 2: Go to my window, press a shortcut, and come back. After: an icon on its way along the bar. 1: Just pick me up. 2: We make room right away. 3: Hold me before a number for a second, and I get a workspace of my own.](images/02-drag.webp)

## 3. An app won't close

Ask it twice. If it's still there, you get the choice.

![Before: a menu with Close. 1: Close. Close! CLOSE! 2: Still here. After: a menu that says Visual Studio Code is still open. 1: Asked twice? Then I step in. 2: One click, and it's really gone.](images/03-stuck.webp)

## 4. You want everything a bit bigger

You can set every size by hand. Or drag one slider, on the bar itself, and watch.

![Before: the settings window. 1: The height is in here… 2: …the corners are in here… 3: …and the gaps are in here. After: a small bar and a big one. 1: Drag me left… 2: …or right. 3: Icons, text, cards: we all grow together.](images/04-size.webp)

## 5. You want another color

The palette sits next to the slider. Pick a light color and the text turns dark by itself.

![Before: a cream bar with text you can't read. 1: Cream? Sure. But my words stayed white. 2: Now set my text color. Then do the next card. After: a color picker, and the bar in five colors. 1: Click the palette. 2: Any color in the world. 3: Light or dark, the words change along.](images/05-color.webp)

## 6. You forget what number 3 was for

So give it a name. Done with it? The bin next to the name takes the workspace away.

![Before: 1: I'm 3. 2: A name? That takes a command in a terminal. After: a text field right above the number. 1: Right-click me. 2: Type a name. Enter. 3: I'm Work now. Nice to meet you.](images/06-names.webp)

## 7. You glance at the bar

And a glance is enough.

![Before: 1: Who's singing? I ran out of room. 2: A small clock, if you lean in. After: 1: The song above, the band below. 2: A big clock. Good night!](images/07-glance.webp)

## 8. And there's more

![1: Dots for every workspace you're not on. 2: Call a machine anything you like. 3: A frame around the whole screen, and the bar grows out of it. 4: Your workspaces, along the edge of the frame.](images/08-more.webp)

**[Everything that changed, as a list →](../../README.md#everything-that-changed)**

---

## Stay up late

[Install what it needs first](../../BUILDING.md), then:

```
git clone -b ioan https://github.com/ioandev/noctalia.git
cd noctalia
just configure release "$HOME/.local"
just build release
just install release
```

It starts out looking like the Noctalia you know. For the look in these pictures, add one file:

```
mkdir -p ~/.config/noctalia
cp docs/before-and-after/wide-awake.toml ~/.config/noctalia/
```

Don't like it? Delete that file and you're back. What you changed in Settings yourself wins over it.

Dragging windows, naming workspaces, and killing stuck apps need [niri](https://github.com/YaLTeR/niri).

<sub>How these were made: real screenshots on niri. “Before” is the official 5.8.0 package with its own settings, chosen to come as close as possible. “After” is this fork with the settings file above, plus a processor meter and two buttons of my own. The song, the band, and the three machines are made up, and the windows are stand-ins. Wallpaper by Bailey Zindel on Unsplash. None of this would exist without the [Noctalia](https://github.com/noctalia-dev/noctalia) team, who made the shell all of this is built on.</sub>
