# sysui stream: framework UI patches, LOS 16 -> LineageOS 18.1

Source: `~/w/device` branch `ct07-r8-arm64`, `patches/lineage-16.0/frameworks/base/0001-0014` and
`patches/lineage-16.0/lineage-sdk/0001`. Target: `$T` (android-11.0.0_r46, LineageOS 18.1).

Output:
- `patches/frameworks/base/0001-0012` apply in order to `$T/frameworks/base`.
- `patches/lineage-sdk/0001` applies to `$T/lineage-sdk`.

All 13 patches pass `patch -p1 -N --dry-run` against `$T`, except 18.1 `0009`. It modifies a
method added by `0008`, so it applies only after `0008`. Applied in sequence on a scratch copy,
all 13 are clean (`work/check.sh`). The resulting files match the scratch git trees.

Authors and subjects are kept from the LOS 16 patches. The Co-Authored-By and Change-Id trailers
of LOS 16 0012/0013/0014 were dropped. Body text was adapted where the A11 change differs.

## LOS 16 patch -> 18.1 result

| LOS 16 | What it does | 18.1 |
|---|---|---|
| fb 0001 NetworkPolicyManagerService invalid subId | no wtf dialog for an empty SIM slot | **ported** as fb 0001. The code is identical in A11. |
| fb 0002 SettingsProvider default IME | overlayable `def_input_method` / `def_enable_input_methods` | **ported** as fb 0002. Inserted at the top of `loadSecureSettings()`. A11 still loads first-boot defaults via DatabaseHelper before the XML migration. The device-a11 overlay already sets both strings (TT9). |
| fb 0003 PWM ENDCALL wakes | red key wakes the screen | **ported** as fb 0003. The `interceptKeyBeforeQueueing` ENDCALL branch is unchanged in A11. |
| fb 0004 power menu D-pad | power menu items reachable | **ported, reworked** as fb 0004. See below. |
| fb 0005 shade reachable | scrims and QSContainerImpl not a focus trap | **ported, partly** as fb 0005. Scrims: same fix. QSContainerImpl is not clickable in A11, so that half is not needed. |
| fb 0006 recents task stack | low-RAM recents usable with keys | **dropped**. See "Recents". |
| fb 0007 recents Clear all | "Clear all" reachable | **dropped**. See "Recents". |
| fb 0008 keyguard PIN/password | PIN and password entry from the keypad | **ported** as fb 0006, without the scramble part. See below. |
| fb 0009 keyguard open bouncer | MENU/OK/arrows open the bouncer, focus kept in it | **ported, moved** as fb 0007. See below. |
| fb 0010 notification list D-pad | rows in list order, scroll out of the shelf, up into QS | **ported** as fb 0008, plus section headers. See below. |
| fb 0011 up into quick tiles | up from the first row goes to the quick tile row | **ported** as fb 0009 (same code; message adapted). |
| fb 0012 QS pages and brightness slider | page edge LEFT/RIGHT keeps the row; slider focus frame and 1/5 steps | **ported** as fb 0010. The code is the same. |
| fb 0013 TileLayout | tile page is not a focus stop | **ported** as fb 0011. The code is the same. |
| fb 0014 QSPanel not focusable | panel is not a focus stop | **ported** as fb 0012. Same code, but it uses the imported `Configuration`. |
| lineage-sdk 0001 BACK/MENU_WAKE_SCREEN defaults | overlayable defaults | **ported** as lineage-sdk 0001. The device-a11 overlay already sets both to true. |

### Details per SystemUI patch

**Power menu (fb 0004).** In A11 the GlobalActionsDialog is rewritten (`global_actions_grid_v2`,
GlobalActionsFlatLayout). HardwareUiLayout is gone. `MultiListLayout.setOutsideTouchListener()`,
which made the layout focusable, is no longer called. The items (`global_actions_grid_item_v2`)
have a `control_background` without a focused state, so the default focus highlight draws on
them. The LOS 16 change is therefore not needed. One new trap remains: `MinHeightScrollView`
holds the device controls and the wallet. It is a ScrollView, so it is focusable, and it fills
the screen below the items. DOWN from the items therefore lands on an empty area. Without a
touchscreen it is made non-focusable; its children stay focusable. The scroll view has no id,
so the patch reaches it as the parent of `global_actions_grid_root`.

**Keyguard PIN/password (fb 0006).** Ported unchanged:
- Pad buttons are not focusable without a touchscreen.
- Digits, DEL and BACK give the focus back to the PIN field.
- BACK deletes a digit and closes the bouncer only when the PIN is empty.
- The password field verifies on DPAD_CENTER.
- The password field gets an English IME hint locale.

Not ported: the "digit types itself" part for the scrambled PIN layout. 18.1 already maps
digits through `KeyguardPINView.getNumberIndex()` (`sNumbers`), so a key clicks the button
that shows its digit. The 18.1 `performNumberClick` is kept.

**Keyguard bouncer (fb 0007).** The A11 StatusBarWindowView is
NotificationShadeWindowView. Its key handling is delegated to
`NotificationShadeWindowViewController` through `InteractionEventHandler`. Changes:
- The interface has a new `interceptLockScreenKey()`. The view calls it right after
  `interceptMediaKey()`, before the children see the key.
- The logic is in the controller. It is the LOS 16 logic with A11 calls:
  - `mStatusBarStateController.getState()`;
  - `!mKeyguardStateController.canDismissLockScreen()` instead of
    `isKeyguardCurrentlySecure()`;
  - `StatusBar.showBouncerIfKeyguard()` instead of `showBouncer(true)`. It was private and is
    now package-private. It calls `StatusBarKeyguardViewManager.showBouncer(true)` while
    the keyguard is showing and not being hidden.
- `shouldUnlockOnMenuPressed()` is protected and already reachable from the same package.
- The only implementor of the interface is the controller's anonymous class (SystemUI tests
  included).

**Notification list (fb 0008).** Same code as LOS 16 on the A11 NotificationStackScrollLayout.
These members exist with the same meaning: `mOwnScrollY`, `setOwnScrollY`, `updateChildren`,
`getScrollRange`, `getPositionInLinearLayout`, `mAmbientState.getInnerHeight()`, `mShelf`,
`mForcedScroll`, `mQsContainer`, `mQsExpanded`, `onKeyguard()`, `isExpanded()`.

A11 adds section headers (`SectionHeaderView`, focusable, with a "clear silent" button). They
are now visited in list order like rows and the footer (`isFocusRow()`).

**Up into the quick tiles (fb 0009).** In A11 the expanded QSPanel is INVISIBLE while QS is
collapsed (`QSFragment.updateQsState`), so the LOS 16 bug does not occur in the same form.
The patch is kept because it is harmless. It also makes the target explicit: the quick tile
row (`R.id.quick_qs_panel`, still present) when it is shown.

## Recents (LOS 16 0006, 0007): dropped

LineageOS 18.1 SystemUI has no recents UI of its own: no RecentsActivity, TaskStackView or
low-RAM layout. `config_recentsComponent` is `OverviewProxyRecentsImpl`. Its
`toggleRecentApps()` forwards to the launcher over IOverviewProxy and does nothing when no
launcher is connected. `config_recentsComponentName` is
`com.android.launcher3/com.android.quickstep.RecentsActivity`.

The CT07 18.1 device tree removes Trebuchet, TrebuchetQuickStep and the other launchers
(`prebuilt/app/key/Android.mk`, `RemoveStockApps`) in favour of KeyLauncher. So on 18.1 the
APP_SWITCH and long-press MENU (`config_longPressOnMenuBehavior` = 2) recents does nothing.
No frameworks/base patch can fix that.

Options for the lead:
- Ship `TrebuchetQuickStepGo` from `packages/apps/Trebuchet`, the Go recents for low-RAM
  devices, as the recents provider. Its D-pad handling would need its own port, in
  `packages/apps/Trebuchet/go`. That is outside this slice.
- Accept no recents, or let KeyLauncher provide a task switcher.

## Not checked (needs a build or the phone)

- No compile was run. Checks done instead:
  - Every member and method that is called was matched against the 18.1 sources.
  - Every resource id used exists: `keyguard_host_view`, `quick_qs_panel`,
    `global_actions_grid_root`.
  - The androidx ViewPager prebuilt has a public, overridable `arrowScroll(int)` (javap on
    `viewpager-1.1.0-alpha01.aar`).
  - All 15 patched Java files go through the javac parser with no syntax errors.
- Nothing was tested on hardware.

## Risks and open points

- **Initial focus in the A11 shade.** The scrim fix removes the focus trap that LOS 16 had. A11
  has other focusable full-size views: NSSL is focusable when scrollable, and so is
  `keyguard_message_area`. FocusFinder could still pick one of them on the first key after the
  shade opens. Check on the phone: open the shade and press DOWN, then UP.
- **DOWN from the quick tiles into the list.** Rows are placed with translations, so FocusFinder
  sees them all at the top of NSSL. LOS 16 had the same behaviour and did not change it.
- **Fully expanding QS from the keypad.** A11 has no expand indicator in the QS header. Whether
  a keypad user can reach the expanded QS (brightness slider, paged tiles) depends on how the
  shade is opened. Examples are `expandSettingsPanel` from KeyLauncher or a key binding. Check
  this before relying on fb 0010/0012.
- **Power menu focus highlight.** It is the platform default focus highlight
  (selectableItemBackground) over `control_background`. It may be faint on the dark items.
  If so, give the items a focused state in `global_actions_grid_item_v2`. If device controls
  or a wallet are available, their own views can still be reached; they are not designed for
  keys.
- **Keyguard.** The device overlay disables the lock screen by default
  (`def_lockscreen_disabled`). fb 0006/0007 matter only once a PIN or password is set. The
  bouncer key path in A11 is: NotificationShadeWindowView, then `interceptLockScreenKey`, then
  the focused PasswordTextView with KeyguardPinBasedInputView as its OnKeyListener. That is the
  same shape as Pie.
- **Notification groups.** In an expanded group, DOWN/UP jumps from a child row to the next
  top-level row. LOS 16 behaves the same.
- **ScrimControllerTest.** Tests that expect a focusable scrim outside AOD would fail. Tests are
  not part of the image build.
