# قراءة سبب عدم الرمي من logcat

المود الآن يقول بالاسم أي بوابة أوقفت الدروب، مرة واحدة لكل شاشة (لا كل إطار).
هذا هو الشيء الوحيد الذي لا تستطيع الاختبارات المحلية أن تعرفه، لأن الشاشات
الحقيقية تختلف عن الشاشات الوهمية في الاختبارات.

الوسم الذي تبحث عنه في logcat هو `AutoArmor`.

## الخطوات

1. فعّل **Drop Armor On Ground** فقط (اترك Clean Up مقفولًا).
2. ابدأ تسجيل logcat.
3. افتح شاشة الجرد الخاصة بك وانتظر ثانية أو اثنتين.
4. أوقف التسجيل وابحث عن `AutoArmor`.

```bash
adb logcat -c && adb logcat | grep AutoArmor
```

## معاني الرسالة

| الرسالة | المعنى |
|---|---|
| `ground drop on this screen: dropped` | الدروب نجح. القطعة على الأرض. |
| `... Drop Armor On Ground is off` | الإعداد لم يصل للمود. عدّل القيمة من القائمة وأعد فتح الشاشة. |
| `... nothing in the inventory is spare armor` | كل قطعة في الجرد تُلبس حاليًا، أو الجرد فارغ. **هذه ليست عطلًا.** |
| `... the manager's collection map was unreadable` | إزاحة خريطة المجموعات `+0x28` مختلفة على بنائك. |
| `... cursor_items is absent, so the layout is unknown` | الشاشة لا تحتوي `cursor_items`، فلا يمكن التأكد من التخطيط. |
| `... something is held on the cursor` | هناك قطعة في إيديك (محمولة بالمؤشر). أفلتها وأعد المحاولة. |
| `... the local player has not been seen` | المود لم يرصد اللاعب بعد؛ انتظر ثانية على الشاشة. |
| `... armor_items answered no stack` | فتحة الدرع لم تُقرأ. |
| `... no inventory collection answered` | لا `combined_hotbar_and_inventory_items` ولا `hotbar_items`/`inventory_items`. |
| `... every candidate is a piece being worn` | لا يوجد شيء غير ملبوس. **هذه ليست عطلًا.** |
| `... the transfer was refused` | الحمولة أو حارس الـvtable رفض الاستدعاء. أرسل السطر كاملًا. |

## ملاحظة مهمة عن "لا يوجد شيء غير ملبوس"

الرمز يرمي **كل قطعة لا تُلبس**. إن كانت كل قطعك في فتحات الدرع، فلا شيء ليرميه،
وهذا سلوك صحيح لا خلل. جرّب وضع قطعة درع إضافية في الجرد (مثل خوذة ثانية)
قبل فتح الشاشة، ثم اقرأ السطر: إن ظهر `nothing in the inventory is spare armor`
أو `every candidate is a piece being worn` فالمشكلة في ما يُعدّ "غير ملبوس"،
وإن ظهر سبب آخر فنحن نعرف البوابة بالضبط.

أرسل الأسطر كما هي، ومنها نعرف أين نصلح.
