# vm5: Windows Terminal / Explorer rename prediction and respace

Base: `origin/master` `1ca3b35c9ec63d357004c0456e87416448a755b7`.

## Conclusion

No product change is made in this branch. The Windows Terminal prediction failure is the same asynchronous whole-eojeol problem fixed by `REO2248/vm5-fix-wordpad-prediction` (`7b4f9e601`). Terminal respace and Explorer rename prediction/respace are constraints of the text stores exposed by those applications: the committed text cannot be addressed through TSF ranges, so mozc-ko cannot verify or replace it without violating the master privacy rules.

## Windows Terminal: prediction

Observed on master with `dlTtmqsl` (`있습니` visible):

- the keys reach the TIP;
- `AllowsSuggestionPolicy` succeeds;
- asynchronous refresh runs;
- the composition target is published successfully;
- the queried word is only one syllable (`wordbytes=3`) on every refresh, because the asynchronous path uses the mutable current prefix rather than the whole eojeol captured when the key was processed.

That is the bug fixed by `7b4f9e601` (`suggestion_word` / exact-word refresh). No additional Terminal-specific product defect was found.

## Windows Terminal: respace

`Ctrl+Shift+Space` reaches the TIP as `kRespace`, and `ReconvertKorean` is entered. The caret selection is empty, but its `ITfRangeACP` extent is `(start=0,length=0)`. No Hangul units can be expanded before or after it, so the target is empty and `ReadSpacingTarget` correctly rejects it.

Windows Terminal keeps enough text-store state for its live composition, but the already committed command-line text is not exposed as addressable TSF text at the caret. Because respace must read and replace exact neighboring text, there is no privacy-preserving TSF implementation for committed text in this application. This also explains why committed-text conversion is unavailable there while composition-time prediction can still work.

## Explorer rename: composition and prediction

Explorer rename accepts an `ITfComposition`, but Explorer externally ends it after every edit session. The next key starts a new composition, so the Korean engine is reset and the filename becomes separated jamo such as `ㅇㅣㅆㅅㅡㅂㄴㅣ.txt`.

A continuation workaround was attempted and rejected: after the external end, the previous preedit cannot be updated because:

- `ITfRange::ShiftStart` does not move backward from the caret (`shifted=0`);
- `ITfRangeACP` exists but reports the caret extent as `(0,0)` even when text is visibly present;
- therefore the IME cannot verify that the text before the caret is still the preedit it owns, nor replace it safely.

Dropping the verification would risk replacing unrelated user text, and using app-specific window messages would bypass TSF and the privacy boundaries. Accordingly prediction candidates cannot be given a valid replacement target in Explorer rename.

## Explorer rename: respace

`Ctrl+Shift+Space` reaches the TIP as `kRespace`, but the rename context is treated as empty/unusable for reconversion and the same unavailable range/ACP coordinates prevent reading or replacing the committed filename text. This is the same legacy transitory-store constraint.

## Legacy Windows apps: Hanja conversion

In legacy apps that use Windows' pure CUAS compatibility mode, mozc-ko cannot read back committed words for Hanja conversion. Press the Hanja shortcut while the word is still being composed (the IME's held preedit). After committing it, for example by pressing Space, you cannot convert that word to Hanja later in that input field.

## Privacy boundary

No relaxation was made to the master policy. Explicit password/private scopes and unverifiable scope transitions remain protected; neighboring text is not read when the range or scope cannot be verified.
