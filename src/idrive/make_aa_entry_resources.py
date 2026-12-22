"""Build the local NbtAndroidAuto plugin package (XML, manifest, text/image zips). Never installs anything.
Usage: python make_aa_entry_resources.py <output-dir>   (libNbtAndroidAuto.so is built separately in the QNX VM)
Text ids 2..9 are the status lines (50..56: the settings pages; checkbox texts are in the XML) the plugin switches between (aa_entry_plugin.cpp kTxt*)."""
from pathlib import Path
import shutil
import sys
import zipfile
import xml.etree.ElementTree as ET

source = Path(__file__).resolve().parent
output = Path(sys.argv[1]).resolve()
output.mkdir(parents=True, exist_ok=True)
for name in ('NbtAndroidAuto.xml', 'NbtAndroidAuto.manifest'):
    ET.parse(source / name)
    shutil.copyfile(source / name, output / name)
# keep every line short: the page shows about 25 characters per line (car 2026-11-08)
GERMAN = {
    1: 'CarPlay',
    2: 'Telefon per USB verbinden',
    3: 'Kein Telefon verbunden',
    4: 'Wird gestartet ...',
    5: 'Geraet verbunden',   # session running (back since 2026-12-04, user; a space 2026-11-30 to 12-04)
    6: 'Telefon neu anstecken',
    7: 'Geraet nicht unterstuetzt',
    8: 'Dienst laeuft nicht',
    9: 'Nur das Telefon anstecken',
    10: 'Bildmodus',
    11: 'Split screen',
    12: 'Full width',
    13: 'Tipp: 16:9 + Split-Screen',
    14: 'Breitbild: etwas weicher',
    15: 'Wechsel: Telefon abziehen',
    16: 'Split screen (aktiv)',
    17: 'Full width (aktiv)',
    18: 'Bildmodus gespeichert',
    19: 'Dienst neu starten',
    20: 'Dienst startet neu',
    21: 'System neu starten',
    22: 'Head Unit jetzt neu starten?',
    23: 'Jetzt neu starten',
    24: 'Startet neu ...',
    25: 'Erst 30 s nach dem Start',
    26: 'Neustart laeuft bereits',
    27: 'Seite erneut oeffnen',
    28: 'Diagnoseserver nicht erreichbar',
    29: 'Neustart abgelehnt',
    30: 'Keine Antwort vom Diagnoseserver',
    31: 'Start at boot: on',
    32: 'Start at boot: off',
    33: 'Setting saved',
    34: 'Start at boot',
    35: 'Show widget at startup: on',
    36: 'Show widget at startup: off',
    37: 'Show widget at startup',
    38: 'Decoder: Software',
    39: 'Decoder: Hardware',
    40: 'Decoder',
    41: 'Widget size: Full width',
    42: 'Widget size: Small',
    43: 'Widget size: Trip only',
    44: 'Widget size: Car only',
    45: 'Widget size',
    46: 'Bitte System neu starten',
    50: 'Einstellungen',
    51: 'Erweitert',
    52: 'Zuruecksetzen',
    53: 'Alle Werte zuruecksetzen?',
    54: 'Ja',
    55: 'Nein',
    56: 'Neustart',
    57: 'Apple CarPlay',
    59: 'CarPlay hoeren',
    60: 'Apple CarPlay hoeren',
    62: 'Einstellungen',
    63: 'Einstellungen',
    67: 'OPTION druecken fuer',
    68: 'Einstellungen.',
    69: 'Einstellungen.',
    79: 'Einstellungen.',
    # Advanced (2026-12-06): the note, the selection rows (by the choice), the TEL and voice rows (by the phone), the
    # selection pages' titles (aa_entry_plugin.cpp kChoices, kTxtTel*, kTxtVoice*)
    80: 'Optionen mit * gelten nach Neustart (unten)',
    81: 'Bei Verbindung oeffnen: Nie',
    82: 'Bei Verbindung oeffnen: Beim Start',
    83: 'Bei Verbindung oeffnen: Immer',
    93: 'Fahrerseite: Automatisch',
    94: 'Fahrerseite: Links',
    95: 'Fahrerseite: Rechts',
    96: 'Farbschema: Automatisch',
    97: 'Farbschema: Tag',
    98: 'Farbschema: Nacht',
    102: 'Sprachtaste halten fuer Siri',
    105: 'Bei Verbindung oeffnen',
    107: 'Fahrerseite',
    108: 'Farbschema',
    # the main page, under the OPTION hint (user 2026-12-06): what a long BACK does there
    109: 'BACK halten: zurueck zum',
    110: 'vorherigen iDrive-Bildschirm.',
    # Advanced (2026-12-06): the row of the forwarded buttons and its page's title
    112: 'Tasten weiterleiten',
    # the trip box's side (2026-12-06): Advanced's row by the choice, its page's title and grey question
    140: 'Position des Trip / Fahrzeug-Overlays: Rechts',
    141: 'Position des Trip / Fahrzeug-Overlays: Links',
    142: 'Overlay-Position',
    143: 'Position des Trip / Fahrzeug-Overlays',
    192: 'Audioquelle *: F3 (Online Entertainment)',
    193: 'Audioquelle *: F6 (wie 2026.12.04)',
    194: 'Audioquelle',
    195: 'CarPlay als Quelle abspielen',
    # About (Settings, user 2026-12-06)
    144: 'Info',
    145: 'NBT AACP, CarPlay fuer BMW NBT',
    146: '\u00a9 2026 Valentin Radu. Alle Rechte vorbehalten.',
    147: 'https://github.com/valinet/nbt-aacp',
    148: 'Freie Software, nur nicht-kommerzielle Nutzung.',
    150: 'Neu starten und Slot A verwenden',
    151: 'Neu starten und Slot B verwenden',
    152: 'Head Unit neu starten und Slot A verwenden?',
    153: 'Head Unit neu starten und Slot B verwenden?',
    # Logging (Advanced, page 56, user 2026-12-07): the row and title, the note on the * (the checkbox's text is in the XML)
    162: 'Protokollierung',
    163: '* Gilt nach einem Neustart',
}
ENGLISH = {
    1: 'CarPlay',
    2: 'Connect phone via USB',
    3: 'No phone connected',
    4: 'Starting ...',
    5: 'Device connected',   # session running (back since 2026-12-04, user)
    6: 'Reconnect the phone',
    7: 'Unsupported device',
    8: 'Service not running',
    9: 'Connect only the phone',
    10: 'Picture mode',
    11: 'Split screen',
    12: 'Full width',
    13: 'Tip: 16:9 + split screen',
    14: 'Widescreen: a bit softer',
    15: 'To switch: unplug phone',
    16: 'Split screen (active)',
    17: 'Full width (active)',
    18: 'Picture mode saved',
    19: 'Restart service',
    20: 'Service restarting',
    21: 'Restart system',
    22: 'Reboot head unit now?',
    23: 'Restart now',
    24: 'Rebooting ...',
    25: 'Not yet: 30 s after boot',
    26: 'Restart already running',
    27: 'Open the page again',
    28: 'Diagnostic server not reachable',
    29: 'Reset refused by the unit',
    30: 'No answer from diagnostic server',
    31: 'Start at boot: on',
    32: 'Start at boot: off',
    33: 'Setting saved',
    34: 'Start at boot',
    35: 'Show widget at startup: on',
    36: 'Show widget at startup: off',
    37: 'Show widget at startup',
    38: 'Decoder: Software',
    39: 'Decoder: Hardware',
    40: 'Decoder',
    41: 'Widget size: Full width',
    42: 'Widget size: Small',
    43: 'Widget size: Trip only',
    44: 'Widget size: Car only',
    45: 'Widget size',
    46: 'Please restart the system',
    50: 'Settings',
    51: 'Advanced',
    52: 'Reset',
    53: 'Reset all values?',
    54: 'Yes',
    55: 'No',
    56: 'Reboot',
    57: 'Apple CarPlay',
    59: 'Listen to CarPlay',
    60: 'Listen to Apple CarPlay',
    62: 'Settings',
    63: 'Settings',
    67: 'Press OPTION for',
    68: 'Settings.',
    69: 'Settings.',
    79: 'Settings.',
    # Advanced (2026-12-06): see the German texts above
    80: 'Options marked * apply after a reboot (last entry)',
    81: 'Open when connected: Never',
    82: 'Open when connected: At startup',
    83: 'Open when connected: Always',
    93: 'Driver side: Automatic',
    94: 'Driver side: Left',
    95: 'Driver side: Right',
    96: 'Color scheme: Automatic',
    97: 'Color scheme: Day',
    98: 'Color scheme: Night',
    102: 'Hold voice button for Siri',
    105: 'Open when connected',
    107: 'Driver side',
    108: 'Color scheme',
    109: 'Hold BACK to go to',
    110: 'previous screen in iDrive.',
    112: 'Forward buttons',
    140: 'Trip / Vehicle overlay position: Right',
    141: 'Trip / Vehicle overlay position: Left',
    142: 'Overlay position',
    143: 'Trip / Vehicle overlay position',
    192: 'Audio source *: F3 (Online Entertainment)',
    193: 'Audio source *: F6 (as in 2026.12.04)',
    194: 'Audio source',
    195: 'Play CarPlay sound as source',
    # About (Settings, user 2026-12-06; 145..148 the user's words, 2026-12-07)
    144: 'About',
    145: 'NBT AACP, CarPlay for BMW NBT',
    146: '\u00a9 2026 Valentin Radu. All rights reserved.',
    147: 'https://github.com/valinet/nbt-aacp',
    148: 'This is free software, non-commercial use only.',
    150: 'Reboot and use slot A',
    151: 'Reboot and use slot B',
    152: 'Reboot head unit and use slot A?',
    153: 'Reboot head unit and use slot B?',
    # Logging (Advanced, page 56, user 2026-12-07): the row and title, the note on the * (the checkbox's text is in the XML)
    162: 'Logging',
    163: '* Applies after a reboot',
}
# The forwarded buttons' row in Advanced (user 2026-12-06; renamed 2026-12-08): 113 + mask, mask 1 MEDIA, 2 TEL,
# 4 NAV (aa_entry_plugin.cpp kTxtRedirectFirst); its page's header on two grey lines, 121 and 122
REDIRECT_FIRST = 113
for texts, row, none, question in (
        (ENGLISH, 'Forward to CarPlay: %s', 'None',
         ('When connected, forward these buttons', 'to CarPlay:')),
        (GERMAN, 'An CarPlay weiterleiten: %s', 'Keine',
         ('Bei Verbindung diese Tasten an', 'CarPlay weiterleiten:'))):
    for mask in range(8):
        keys = [name for bit, name in ((1, 'MEDIA'), (2, 'TEL'), (4, 'NAV')) if mask & bit]
        texts[REDIRECT_FIRST + mask] = row % (', '.join(keys) if keys else none)
    texts[121], texts[122] = question
# "Audio gain" (Advanced, user 2026-12-08): the gauge's text by its value, -24 .. +24 dB in 3 dB steps
# (aa_entry_plugin.cpp kGain: GAIN_FIRST + step; 175 .. 191, 183 = 0 dB)
GAIN_FIRST = 175
for texts, prefix in ((ENGLISH, 'Audio gain'), (GERMAN, 'Lautstaerke')):
    for i in range(17):
        db = -24 + 3 * i
        texts[GAIN_FIRST + i] = '%s: %s dB' % (prefix, '0' if db == 0 else '%+d' % db)
# The status lines once more for the full-screen page (state 13, iDrive's TerminalUI type; user 2026-12-04): there an
# element of iDrive's covers the line's start, so these copies start with HOLD_PAD spaces. Ids HOLD_FIRST.. in the
# order of HOLD_STATUS; the plugin maps them the same way (aa_entry_plugin.cpp, kHoldPadFirst).
HOLD_PAD = 30   # 20 until 2026-12-04 (car: "Device connected" lost its "Devi")
HOLD_FIRST = 70
HOLD_STATUS = (2, 3, 4, 5, 6, 7, 8, 9, 46)
for texts in (GERMAN, ENGLISH):
    for i, base in enumerate(HOLD_STATUS):
        texts[HOLD_FIRST + i] = ' ' * HOLD_PAD + texts[base].strip() if texts[base].strip() else texts[base]
    # the two lines under the status, where the settings are (user 2026-12-04): "Press OPTION for" (67), then
    # "Settings." (79; 68 / 69 kept as aliases); under them what a long BACK does (109 / 110, user 2026-12-06); padded alike
    for i in (67, 68, 69, 79, 109, 110):
        texts[i] = ' ' * HOLD_PAD + texts[i]
languages = ['de', 'en-UK', 'en-US', 'es-US', 'es-ES', 'fr-FR', 'fr-CA', 'it', 'pt', 'ru']
with zipfile.ZipFile(output / 'NbtAndroidAuto_ALL_Texts.zip', 'w', zipfile.ZIP_DEFLATED) as archive:
    for language in languages:
        texts = GERMAN if language == 'de' else ENGLISH
        body = '100000=' + language + '\n' + ''.join('%d=%s\n' % (k, v) for k, v in sorted(texts.items()))
        archive.writestr(language + '.txt', body)
with zipfile.ZipFile(output / 'NbtAndroidAuto_ALL_Images.zip', 'w'):
    pass
print('Local package resources created:', output)
