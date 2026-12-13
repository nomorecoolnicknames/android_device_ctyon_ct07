# apps stream: Dialer, Contacts, FMRadio, Settings, Telephony, APNs (LOS 16 -> 18.1)

Patches are in `patches/<project path>/`. Every series applies in order to a copy of the
`$T` files (`work/check.sh patches` runs both checks). The first patch of each series also passes
`patch -p1 -N --dry-run` against `$T` on its own. A later patch fails that standalone dry run only
where it builds on an earlier one in the same series, which is expected.
Nothing was compiled or run on the phone. The API checks are listed at the end.

## Status of every LOS 16 patch

### packages/apps/Dialer

The 18.1 Dialer has no DialtactsActivity screen any more. `com.android.dialer.app.DialtactsActivity`
is only an alias for `main.impl.MainActivity`. With the default flags `isNewPeerEnabled=false`,
`enable_new_favorites_tab=false` and `new_call_log_fragment_enabled=false`, MainActivity runs
`OldMainActivityPeer`. Dialpad and search are handled by `MainSearchController`, which uses
`DialpadFragment` and `NewSearchFragment`. The tabs are `OldSpeedDialFragment` (a GridView of
PhoneFavoriteTileView), the old `CallLogFragment` and `ContactsFragment`.

| 16.0 | 18.1 | status |
|---|---|---|
| 0001 hardware keypad dialling (digits, CALL, BACK) | 0001 | ported. `MainActivity.dispatchKeyEvent` calls `OldMainActivityPeer.dispatchKeyEvent`, which calls `MainSearchController.onHardwareKey` (opens the dialpad, then `executePendingTransactions`), which calls `DialpadFragment.onHardwareKey` (same key logic as 16.0). `MainSearchController.isDialpadVisible()` is now public. A digit typed while call log multiselect is on ends multiselect first, like the dialpad FAB does. |
| 0002 D-pad leaves the main layout | - | not needed. The 18.1 `main_activity.xml` root (`root_layout`, a RelativeLayout) is not focusable and does not block descendant focus, so the problem from 16.0 (`dialtacts_mainlayout` focusable over the whole window) does not exist. Whether the D-pad reaches every element of the 18.1 main screen (toolbar search bar, bottom nav, FAB) could not be checked without the phone. |
| 0003 CALL calls the focused call log entry | 0002 | ported into `OldMainActivityPeer.callFocusedCallLogEntry`. The ids are the same in 18.1 (`call_log_list_item`, `primary_action_button`). |
| 0006 CALL on a call log entry from any of its views | 0002 | ported. Folded into 0002: the entry is found among the parents of the focused view. |
| 0004 InCallUI: answer and DTMF from a keypad | 0003 | ported unchanged in behaviour. `InCallActivity.onKeyDown` and `AnswerMethodFactory.needTwoButton` (18.1 uses `activity.isInMultiWindowMode()`). |
| 0005 CALL calls the highlighted contact | 0004 | ported. Contacts tab: same tag on `ContactViewHolder` and `ContactsFragment.getContactUri(View)`, then the call goes through `MainOnPhoneNumberPickerActionListener.onPickDataUri`, which uses PhoneNumberInteraction. Speed dial: same `AbsListView` selected `PhoneFavoriteTileView` code. Search: 18.1 uses `NewSearchFragment` (a RecyclerView) instead of RegularSearchFragment/DialerPhoneNumberListAdapter. The new `NewSearchFragment.getVoiceCallRow(View)` returns the row when its view holder places a voice call on click: `SearchContactViewHolder`, `NearbyPlaceViewHolder`, `DirectoryContactViewHolder`, or `SearchActionViewHolder` with `MAKE_VOICE_CALL`. Add contact, SMS and video call rows are ignored. Extra: the 18.1 contacts tab (`ContactsFragment.newInstance(ADD_CONTACT)`) also lists contacts without a phone number. `MainActivity.interactionError` threw on `CONTACT_NOT_FOUND` / `CONTACT_HAS_NO_NUMBER`, so CALL on such a contact would have crashed the dialer. Those two codes are now logged and ignored. |

Additional change in 0001: the dialpad's CALL dials only on the release of a press whose down
event the dialpad also saw (`event.getDownTime()` must match), and not when the press was
cancelled. 16.0 dialled on any CALL up event.

### packages/apps/Contacts

All 4 were ported unchanged. They apply with `git am` onto 18.1, where Contacts is AndroidX but
these code paths are the same. Checked against 18.1: `CallUtil.getCallIntent(String)` and
`getCallUri(String)`, `ContactEntryListFragment.getListView()/getAdapter()`,
`ContactListAdapter.getContactUri(int)`, `MultiSelectContactsListFragment.getActionBarAdapter()`,
`ActionBarAdapter.isSelectionMode()`, `R.id.menu_save`, and the imports already present in
PeopleActivity (`Uri`, `ContentUris`, `ContactsContract`, `GravityCompat`). Contacts builds against
`system_current`, and `AsyncTask` is deprecated there, so the build will warn but not fail.

| 16.0 | 18.1 | status |
|---|---|---|
| 0001 Save in the options menu without a touchscreen | 0001 | ported |
| 0002 CALL calls the highlighted contact (CallContactInteraction) | 0002 | ported |
| 0003 CALL falls back to the dialer without the phone permission | 0003 | ported |
| 0004 CALL on the own profile opens it | 0004 | ported |

### packages/apps/FMRadio

The 18.1 FMRadio is the same MediaTek app (`/dev/fm` JNI in `jni/fmr`, FmService/FmNative). Apart
from the patched lines, `FmService.java`, `FmMainActivity.java`, `fmr_core` and `libfm_jni.cpp`
are identical to 16.0. `$T` already contains some keypad/MTK work that is not stock A11:
`ACCESS_BROADCAST_RADIO` and `CAPTURE_AUDIO_OUTPUT` in the manifest, and
`-Wno-unused-parameter -Wno-unused-variable -Wno-unused-function` in `jni/fmr/Android.mk`.

| 16.0 | 18.1 | status |
|---|---|---|
| 0001 internal antenna with ro.mtk_fm_short_antenna_support | 0001 | ported unchanged. FmService already uses hidden APIs (AudioPatch etc.), so `SystemProperties` is usable. |
| 0002 activity honours the short antenna | 0002 | ported unchanged |
| 0003 powerUp frequency in 10 kHz units | 0003 | ported unchanged (same fmr_core) |
| 0004 libfmjni without -Werror | - | not needed. `$T`'s `jni/fmr/Android.mk` already turns off exactly those warnings (and -Wunused-function). That file's comment says it builds clean with them. 16.0 also had `-Wno-error`. If another warning shows up, the build will tell. |
| 0005 power up on launch configurable | 0004 | ported unchanged (`config_powerUpOnLaunch`, default true; the device overlay sets false if wanted) |

### packages/apps/Settings

| 16.0 | 18.1 | status |
|---|---|---|
| 0001 keep the D-pad focus on a Wi-Fi network | 0001 | ported to `WifiSettings2`. A11 turns on `settings_wifitracker2` by default (FeatureFlagUtils DEFAULT_FLAGS, and in `$T`), so `WifiSettings.onCreate` forwards to WifiSettings2, and that is the list on screen. The code is the same with AndroidX types (`androidx.preference.PreferenceGroupAdapter`, `androidx.recyclerview.widget.RecyclerView`). javap on the prebuilt preference-1.2.0-alpha01 shows that `getItem(int)` and `getPreferenceAdapterPosition(String)` are public. The `SettingsPreferenceFragment` generated-ids hunk is unchanged. The legacy `WifiSettings` (used only with the flag off) is not patched. Original author and Change-Id kept. |

### packages/services/Telephony

| 16.0 | status |
|---|---|
| 0001 Advanced row of the mobile network settings | not needed. In A11 the mobile network page belongs to Settings (`network/telephony/MobileNetworkSettings`, `mobile_network_settings.xml` with `initialExpandedChildrenCount="8"`). `AdvancedOptionsPreference` no longer exists in Telephony. The "Advanced" row is androidx `ExpandButton`, and javap shows that its constructor sets icon, title and summary, so it is not blank before a rebind. Not checked on the phone: whether the network type preference sits behind that row. |

### vendor/lineage -> vendor/apn

In 18.1 the APN list is no longer `vendor/lineage/prebuilt/common/etc/apns-conf.xml`. It is built
from `vendor/apn/*.xml` (genrule `apns-conf`, `make-apns.sh` + xmllint). Both patches now target
`vendor/apn/RU.xml`, and the file was normalised with the project's `format.py`.

| 16.0 | 18.1 | status |
|---|---|---|
| 0001 add T-Mobile, SberMobile, VTB, Gazprombank, MOTIV, Letai | 0001 | partly present. RU.xml already has 250/26 VTB, 250/45 GPB, 250/50 SberMobile and 250/62 m.tinkoff. Added: 250/27 Letai (internet.letai.ru), 250/35 MOTIV (inet.ycc.ru, motiv/motiv), 250/62 tt. format.py sorts by carrier name, so the m.tinkoff row was renamed "Tinkoff Mobile" -> "T-Mobile Internet" (the 16.0 name) to keep it ahead of "T-Mobile tt", in the same order as 16.0. |
| 0002 drop Beeline on 250/11 and ETK on 250/01 | 0002 | ported. All three rows were still present in RU.xml. |

## Call safety (Dialer, InCallUI, Contacts)

- **Digits never dial.** Keypad digits, `*` and `#` only open the dialpad and go through
  `DialpadFragment.keyPressed()`, which plays the DTMF tone and inserts the character. Holding 0
  gives `+`. Holding 1 is NOT mapped to voicemail, unlike the on-screen key, so no long press places
  a call. The stock as-you-type `SpecialCharSequenceMgr` still runs on the text: `*#06#`, secret
  codes, SIM phonebook `N#` (fills the field), and the PIN/PUK MMI `**04*...#`. None of them
  places a call.
- **Dialpad CALL**: dials the typed number on the release of a CALL press that went down in the
  dialpad and was not cancelled. Any other CALL up event is ignored. With an empty field CALL only
  puts the last dialled number back into the field (stock `handleDialButtonClickWithEmptyDigits`).
  The user has to press CALL again to dial it. That code also has a CDMA-only "empty flash" branch,
  which does not apply on the GSM CT07.
- **Emergency numbers**: the port adds no path that dials an emergency number by itself. A
  user who types e.g. 112 and presses CALL gets the emergency call through the stock
  `handleDialButtonPressed` -> `PreCall` path, like the on-screen dial button. That has to keep
  working. The Contacts app sends `ACTION_CALL`, and Telecom
  (`NewOutgoingCallIntentBroadcaster`) turns an emergency number from a non-dialer app into
  the system dialer with the number filled in, so there too a second explicit CALL is needed.
- **CALL on a highlighted item** (call log entry, contact, speed dial tile, voice-call search row,
  Contacts list): acts only on the CALL key down with repeat count 0. It runs only when the
  dialpad is hidden and the D-pad focus is on that item. It does the same thing as a click on the
  item. A contact with several numbers first opens a number picker, and the user picks the number
  with OK. That is the stock PhoneNumberInteraction dialog in Dialer and CallContactInteraction in
  Contacts. Contacts' own profile ("Me") is opened, not called. A Dialer contact without a number
  does nothing.
- **InCallUI**: digits open the in-call dialpad and send DTMF only while there is an outgoing or
  active call (`CallList.getOutgoingOrActive()`). They never start a call. The two-button answer
  screen only answers or declines an incoming call. CALL and END handling is the stock
  PhoneWindowManager / `InCallPresenter.handleCallKey`.

## Not checked without a build or the phone, and risks

- No compile was possible. Signatures were checked by hand against the 18.1 sources, and javap
  was run on the prebuilt androidx preference 1.2.0-alpha01 and support recyclerview-v7 28.0.0
  (`findContainingItemView`, `getChildViewHolder`). Dialer resources: `R.id.digits`,
  `call_log_list_item`, `primary_action_button` and `click_target` are used through the per-package
  R classes, which `--extra-packages` generates for `com.android.dialer.main.impl`, `contactsfragment`
  etc. (packages.mk). `SearchActionViewHolder.getAction()` is package-private and is
  `@VisibleForTesting`. It is called from `NewSearchFragment` in the same package.
- Dialer: opening the dialpad from a key relies on `executePendingTransactions()` running
  `DialpadFragment.onResume` -> `onHiddenChanged(false)` -> `onDialpadShown` -> `slideUp`, so
  `isDialpadVisible()` is true before the digit is delivered. If the dialpad is in the middle of
  sliding down (hidden after the animation), the first digit may be dropped. That is harmless.
- Dialer: D-pad focus on the 18.1 main screen (bottom nav, FAB, toolbar search bar, RecyclerView
  rows) is untested on the device. Rows with click listeners are focusable by default
  (FOCUSABLE_AUTO). The search box `EditText` blocks the keypad keys while it has the focus,
  as on 16.0.
- Dialer: if the lead enables `isNewPeerEnabled` or the new speed dial or call log fragments, the
  keypad support does not cover them. MainActivity only forwards to OldMainActivityPeer.
- Settings: WifiSettings2 behaviour with WifiPickerTracker updates was not tested. The legacy
  WifiSettings is not patched.
- FMRadio: `ro.mtk_fm_short_antenna_support=true` and the `config_powerUpOnLaunch` overlay
  value must come from the device tree, as on 16.0.
- APNs: the 250/62 rename only changes the displayed name.
