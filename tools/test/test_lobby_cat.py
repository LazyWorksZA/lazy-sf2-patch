"""Checks the built lobby archive (build\\Release\\LazySF2PatchLobby.cat) from the outside, with catx.

Run: python -I tools/test/test_lobby_cat.py   (from the repo root, after .\\build.ps1)
"""
import os
import struct
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import catx  # noqa: E402

CAT = os.path.join(ROOT, 'build', 'Release', 'LazySF2PatchLobby.cat')

# screen section, its screen file, its text file
SCREENS = [
    ('NetworkConnectScreen', 'NetworkConnectScreen.INI', 'LazySF2PatchConnect.STR'),
    ('LazyLobbyHostScreen', 'LazyLobbyHostScreen.INI', 'LazySF2PatchHost.STR'),
    ('LazyLobbyJoinScreen', 'LazyLobbyJoinScreen.INI', 'LazySF2PatchJoin.STR'),
    ('LazyLobbyBriefScreen', 'LazyLobbyBriefScreen.INI', 'LazySF2PatchBrief.STR'),
    ('LazyLobbyBriefPopup', 'LazyLobbyBriefPopup.INI', 'LazySF2PatchBriefEdit.STR'),
    ('LazyLobbyBriefChanges', 'LazyLobbyBriefChanges.INI', 'LazySF2PatchBriefChanges.STR'),
    ('LazyLobbyHangarScreen', 'LazyLobbyHangarScreen.INI', 'LazySF2PatchHangar.STR'),
    ('LazyLobbyHostDoneScreen', 'LazyLobbyHostDoneScreen.INI', 'LazySF2PatchHostDone.STR'),
    ('LazyLobbyDebriefHostScreen', 'LazyLobbyDebriefHostScreen.INI', 'LazySF2PatchDebriefHost.STR'),
    ('LazyLobbyDebriefJoinScreen', 'LazyLobbyDebriefJoinScreen.INI', 'LazySF2PatchDebriefJoin.STR'),
    ('LazyLobbyLoadoutScreen', 'LazyLobbyLoadoutScreen.INI', None),  # stock text file: none of ours
    ('LazyLobbySingleMissionScreen', 'LazyLobbySingleMissionScreen.INI', None),
    ('LazyLobbyBriefHostScreen', 'LazyLobbyBriefHostScreen.INI', 'LazySF2PatchBriefHost.STR'),
]
# screens whose menu code is the stock one, not the proxy
STOCK_CODE = {'LazyLobbyHangarScreen.INI': 'HangarScreen', 'LazyLobbyDebriefHostScreen.INI': 'DebriefScreen',
              'LazyLobbyDebriefJoinScreen.INI': 'DebriefScreen', 'LazyLobbyLoadoutScreen.INI': 'LoadoutScreen',
              'LazyLobbySingleMissionScreen.INI': 'SingleMissionScreen'}
# screens that use a stock text file: its name
STOCK_TEXT = {'LazyLobbyLoadoutScreen.INI': 'LoadoutScreen.str', 'LazyLobbySingleMissionScreen.INI': 'SingleMissionScreen.str'}
HANGAR_ITEMS = ['LazyLobbySystemMenu', 'LazyHangarSummary', 'LazyHangarHeading', 'LazyHangarDate', 'LazyHangarBriefings', 'LazyHangarLoadout',
                'LazyHangarMap', 'LazyHangarRoster', 'LazyHangarFly', 'LazyHangarBack', 'LazyHangarTitle', 'LazyHangarDone']
# stock include files a screen needs besides the three shared style files
EXTRA_INCLUDES = {
    'LazyLobbyBriefScreen.INI': ['menu_new_wp_button.ini', 'menu_delete_button.ini', 'menu_edit_button.ini', 'menu_prev_button.ini',
                                 'menu_next_button.ini', 'menu_zoom_in_button.ini', 'menu_zoom_out_button.ini'],
    'LazyLobbyBriefHostScreen.INI': ['menu_new_wp_button.ini', 'menu_delete_button.ini', 'menu_edit_button.ini', 'menu_prev_button.ini',
                                     'menu_next_button.ini', 'menu_zoom_in_button.ini', 'menu_zoom_out_button.ini'],
    'LazyLobbyBriefPopup.INI': ['menu_close_button.ini', 'menu_accept_button.ini'],
    'LazyLobbyBriefChanges.INI': ['menu_close_button.ini'],
}
GLOBAL_KEYS = {'TXT_MENU_BACK', 'TXT_MENU_BACK_MAIN_INFO', 'TXT_MENU_SYSTEMMENU_INFO'}


def parse_str(data):
    """The stock .STR form: u32 value bytes, u32 count, 32-byte key slots, NUL-ended 8-bit values."""
    value_bytes, count = struct.unpack_from('<II', data, 0)
    assert len(data) == 8 + count * 32 + value_bytes
    keys = [data[8 + i * 32:8 + i * 32 + 32].split(b'\0')[0].decode('ascii') for i in range(count)]
    values = data[8 + count * 32:].split(b'\0')[:count]
    return dict(zip(keys, [v.decode('ascii') for v in values]))


@unittest.skipUnless(os.path.exists(CAT), 'build the mod first (.\\build.ps1)')
class BuiltLobbyCat(unittest.TestCase):
    def setUp(self):
        self.data = open(CAT, 'rb').read()
        self.files = {n: self.data[o:o + s] for n, o, s in catx.read_entries(self.data)}

    def ini(self, name):
        raw = self.files[name]
        self.assertEqual(raw[:2], b'\xff\xfe')
        return raw[2:].decode('utf-16-le')

    def test_holds_the_screens_and_their_texts(self):
        want = sorted(f for _, ini, text in SCREENS for f in (ini, text) if f)
        self.assertEqual(sorted(self.files), want)

    def test_lists_the_extensions_the_game_searches_for(self):
        self.assertEqual(sorted(catx.read_extensions(self.data)), ['INI', 'STR'])

    def test_each_ini_is_utf16_with_a_bom_and_names_its_code_and_text(self):
        for screen, ini_file, text_file in SCREENS:
            ini = self.ini(ini_file)
            self.assertIn('[%s]\r\n' % screen, ini)
            self.assertIn('MenuCodeDLL=%s\r\n' % STOCK_CODE.get(ini_file, '..\\Core\\LazySF2PatchNet.dll'), ini)
            self.assertIn('TextFilename=%s\r\n' % (text_file.replace('.STR', '.str') if text_file else STOCK_TEXT[ini_file]), ini)

    def test_each_ini_ends_with_the_shared_style_includes(self):
        for _, ini_file, _ in SCREENS:
            ini = self.ini(ini_file)
            for inc in ('MenuSetting.ini', 'InfoTextSetting.ini', 'MouseAnimation.ini'):
                self.assertIn('#include "%s"\r\n' % inc, ini)

    def test_screens_with_stock_button_files_include_them(self):
        for ini_file, files in EXTRA_INCLUDES.items():
            ini = self.ini(ini_file)
            for f in files:
                self.assertIn('#include "%s"\r\n' % f, ini)

    def test_hangar_has_the_stock_item_numbers_and_the_done_button_opens_the_alias(self):
        ini = self.ini('LazyLobbyHangarScreen.INI')
        for i, name in enumerate(HANGAR_ITEMS, 1):
            self.assertIn('MenuItem%03d=%s\r\n' % (i, name), ini)
        self.assertNotIn('MenuItem013=', ini)
        self.assertIn('[LazyHangarFly]\r\nMenuItemType=INACTIVE\r\n', ini)
        self.assertIn('DestinationMenu=LazyLobbyHostDoneScreen\r\n', ini)
        self.assertIn('[SummaryText]\r\nRightColPosition=', ini)
        self.assertIn('#include "TitleTextSetting.ini"\r\n', ini)
        self.assertNotIn('DestinationMenu=HangarScreen', ini)

    def test_debrief_screens_lead_every_exit_to_the_lobby(self):
        for ini_file, lobby in (('LazyLobbyDebriefHostScreen.INI', 'LazyLobbyHostScreen'), ('LazyLobbyDebriefJoinScreen.INI', 'LazyLobbyJoinScreen')):
            ini = self.ini(ini_file)
            nav = ini[ini.index('[Navigation]\r\n'):]
            nav = nav[:nav.index('\r\n\r\n')]
            for key in ('SingleMissionScreen', 'AwardScreen', 'HangarScreen', 'MainMenu'):
                self.assertIn('%s=%s' % (key, lobby), nav)
            self.assertIn('MenuItem013=LazyDebriefTitle\r\n', ini)
            self.assertIn('BackgroundImage=DebriefScreen.JPG\r\n', ini)
            self.assertNotIn('UseSetBackground', ini)
            self.assertIn('[LazyDebriefRefly]\r\nMenuItemType=INACTIVE\r\n', ini)
            self.assertNotIn('DestinationMenu=MainScreen', ini)

    def test_done_alias_is_the_host_screen_under_its_own_name(self):
        host = self.ini('LazyLobbyHostScreen.INI')
        alias = self.ini('LazyLobbyHostDoneScreen.INI')
        self.assertEqual(alias.replace('[LazyLobbyHostDoneScreen]', '[LazyLobbyHostScreen]', 1).replace('LazySF2PatchHostDone.str', 'LazySF2PatchHost.str'), host)

    def test_every_screen_has_its_own_text_file(self):
        own = [t for _, _, t in SCREENS if t]
        self.assertEqual(len(set(own)), len(own))
        for _, ini_file, text_file in [x for x in SCREENS if x[2]]:
            self.assertIn('TextFilename=%s\r\n' % text_file.replace('.STR', '.str'), self.ini(ini_file))
            self.assertNotIn('NetworkConnectScreen.str', self.ini(ini_file))

    def test_each_ini_holds_only_its_own_screen(self):
        for screen, ini_file, _ in SCREENS:
            ini = self.ini(ini_file)
            for other, _, _ in SCREENS:
                if other != screen:
                    self.assertNotIn('[%s]' % other, ini)

    def test_every_text_key_of_each_ini_is_in_its_str_or_global(self):
        for _, ini_file, text_file in [x for x in SCREENS if x[2]]:
            ini = self.ini(ini_file)
            rows = parse_str(self.files[text_file])
            keys = set()
            for line in ini.split('\r\n'):
                k, _, v = line.partition('=')
                if k in ('TextStringID', 'InfoTextStringID', 'DefaultTextStringID') and v:
                    keys.add(v)
            self.assertEqual(keys - GLOBAL_KEYS, set(rows), ini_file)
            self.assertTrue(all(rows.values()))



@unittest.skipUnless(os.path.exists(CAT), 'build the mod first (.\\build.ps1)')
class BuiltLobbyLoadout(unittest.TestCase):
    def test_loadout_includes_the_stock_file_and_parks_fly(self):
        data = open(CAT, 'rb').read()
        files = {n: data[o:o + s] for n, o, s in catx.read_entries(data)}
        ini = files['LazyLobbyLoadoutScreen.INI'][2:].decode('utf-16-le')
        self.assertIn('MenuItem026=CancelButton\r\n', ini)
        self.assertIn('MenuItem027=LazyLoadoutFly\r\n', ini)
        self.assertIn('MenuItem062=InvoiceTitle\r\n', ini)
        self.assertIn('[LazyLoadoutFly]\r\nMenuItemType=INACTIVE\r\n', ini)
        self.assertIn('#include "LoadoutScreen.ini"\r\n', ini)
        self.assertLess(ini.index('[LazyLoadoutFly]'), ini.index('#include "LoadoutScreen.ini"'))
        self.assertNotIn('[FlyButton]', ini)


@unittest.skipUnless(os.path.exists(CAT), 'build the mod first (.\\build.ps1)')
class BuiltLobbySingleMission(unittest.TestCase):
    def test_single_mission_includes_the_stock_file_and_keeps_its_numbers(self):
        data = open(CAT, 'rb').read()
        files = {n: data[o:o + s] for n, o, s in catx.read_entries(data)}
        ini = files['LazyLobbySingleMissionScreen.INI'][2:].decode('utf-16-le')
        names = ['SystemMenuHotspot', 'NewMissionButton', 'LoadMissionButton', 'LazySingleMissionCancel', 'LazySingleMissionAccept',
                 'NewMissionSubMenu', 'LoadMissionSubMenu', 'DeleteButton', 'MissionEditorButton', 'SingleMissionScreenTitle']
        for i, name in enumerate(names, 1):
            self.assertIn('MenuItem%03d=%s\r\n' % (i, name), ini)
        self.assertNotIn('MenuItem011=', ini)
        self.assertIn('[LazySingleMissionCancel]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=LazyLobbyHostScreen\r\n', ini)
        self.assertIn('[LazySingleMissionAccept]\r\nMenuItemType=TEXTBUTTON\r\nDestinationMenu=LazyLobbyHangarScreen\r\n', ini)
        self.assertIn('#include "SingleMissionScreen.ini"\r\n', ini)
        self.assertLess(ini.index('[LazySingleMissionAccept]'), ini.index('#include "SingleMissionScreen.ini"'))
        for stock in ('[CancelButton]', '[AcceptButton]', 'DestinationMenu=MainScreen', 'DestinationMenu=HangarScreen'):
            self.assertNotIn(stock, ini)


if __name__ == '__main__':
    unittest.main()


