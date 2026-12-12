# Garfield 2 Autosplitter

## Setup

1. Download `Garfield2Autosplitter.exe` from the [latest release](../../releases/latest) and put it in its own folder. Your settings are saved in `autosplitter.ini` next to it.
2. In your timer (e.g. LiveSplit), turn on **global hotkeys** and check which keys you use for **split** and **reset**.
3. Open the autosplitter. Click **Set** next to *Split key* and press your timer's split key. Do the same for *Reset key*.
4. Choose the options:
   - **Reset automatically when back at the main menu**: resets the timer when you quit to the menu. A finished run is never reset.
   - **Combine the first Hall missions**: tick this if Hall tutorials 1–3 are one split in your splits.
5. Press **Start** before choosing New Game. The timer starts on New Game and splits on every mission and on the boss.

## Troubleshooting

| Problem | Possible solution |
| --- | --- |
| Windows says "Windows protected your PC" | Click **More info**, then **Run anyway**. The exe isn't signed. |
| Log stays at "waiting for Garfield 2 (overlay.exe)" | Start the game. The autosplitter looks for the game's `overlay.exe`. |
| Log says "CAN'T FIND THE GAME'S LOG FILE" | Install the game outside `Program Files` (e.g. `C:\Games`), or run the game as administrator. |
| Log shows SPLIT but the timer doesn't react | Turn on global hotkeys in the timer. Check that the keys set in the autosplitter match the timer's hotkeys. If the timer runs as administrator, run the autosplitter as administrator too. |
| Log says "no SPLIT key set" or "no RESET key set" | Set the key with the **Set** button. |
| Splits are out of step from the start of the run | Check the **Combine the first Hall missions** option. It must match whether your splits have one or three Hall tutorial segments. |
| A split is missed (e.g. the boss) | Press **Start** before choosing New Game, not in the middle of a run. |
| The timer resets when you don't want it to | Untick **Reset automatically when back at the main menu**. |
| Antivirus warns about the exe | The autosplitter simulates key presses, and it watches the keyboard only while you set a key. Allow it in your antivirus. |

## AI usage
<table>
  <tr>
    <td align="center" width="64">
      <a href="https://github.com/knuutti/knuutti#ai-usage-labels"><img src="https://raw.githubusercontent.com/knuutti/knuutti/main/assets/ai-generated.png" alt="AI Generated" width="48" height="48"/></a>
    </td>
    <td>
      <b>AI Generated</b>: Research for the autosplitter logic as well as the code generation done fully by AI (Claude Opus 5.5)
    </td>
  </tr>
</table>

See the [AI usage label definitions](https://github.com/knuutti/knuutti#ai-usage-labels) for details.