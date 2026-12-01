# Phone Audio Link

A Windhawk mod that adds an **Audio Link** button to the Windows taskbar, allowing you to use your PC as a speaker for your phone through Bluetooth.

## Requirements

- Windows with Bluetooth support.
- Your phone must be paired with your PC.
- [Windhawk](https://windhawk.net/) 1.7.3 or newer.
- x86-64 architecture.

**Tested on Windhawk 1.7.3.** Newer versions are likely compatible but have not been tested.

## How to Use

1. Pair your phone with your PC via Bluetooth.
2. Click the **Audio Link** button on your taskbar.
3. Wait for the connection to complete.
4. Once connected, your phone's name will appear on the button.

To disconnect, simply click the button again.

## Features

- Direct integration with the Windows 11 taskbar.
- Automatic device detection.
- Remembers the last successfully connected device.
- Connect and disconnect with a single click.
- System tray fallback when taskbar integration is unavailable.
- Customizable button placement.

## Settings

### Button Position

Choose where the Audio Link button appears:

- **After battery icon:** Places the button after the battery icon.
- **Before clock:** Places the button before the clock.
- **Before icons:** Places the button before the notification area icons.

### Phone Name (Optional)

Specify your phone's name to automatically select it when connecting.
The name can be partial and is not case-sensitive.
If left empty, the mod uses the last successfully connected device or the first available device.

## Technical Details

- **Language:** C++
- **Platform:** Windhawk
- **Audio API:** Windows `AudioPlaybackConnection` (WinRT)
- **Architecture:** x86-64

- **Known Issue:** The first connection may require a second attempt. If the extension connects to your phone but no audio is being played through your PC, try playing any sound on your phone and reconnecting. This may be necessary to activate audio mirroring on the first connection.
