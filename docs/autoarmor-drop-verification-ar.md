# التحقق من دروب Auto Armor

هذا المجلد يحوي أداتين للتحقق من الاستدعاء الأصلي الذي تستخدمه ميزة **Drop Armor On Ground**:

| الملف | الوظيفة |
|---|---|
| `verify_handle_drop.py` | يجد جدول `ContainerManagerController` الحقيقي عبر RTTI و relocations، ويتحقق من slot 23 وشكل الحمولة من كود AArch64 |
| `verify_manager_vtables.py` | يسرد كل جداول مديري الحاويات، ويتحقق من wrapper الأساسي و override الخاص بشاشة الجرد `CraftingContainerManagerController` |

كلاهما يقرأ `libminecraftpe.so` فقط، ولا يعدّله ولا يشغّل اللعبة.

## ما الذي يثبته الإصدار 11

على مكتبة 1.26.60.x المدعومة:

1. عنوان vtable الأساسي هو `0x13d357a8`، وليس بداية كائن RTTI الذي يسبقه.
2. slot 23 هو `0x101327cc`.
3. الـwrapper ينقل الحمولة في `x2/x3` ثم يستدعي التنفيذ المشترك عند `0x101327d8`.
4. `ItemTransferAmount` طولها 12 بايت، وتخطيطها:

```text
+0x00  int32 tag       RequestAmount=0, TakeType=1, PlaceType=2
+0x04  int32 value
+0x08  uint8 hasLimit
```

5. الكلمة المنخفضة من `x2` هي `tag`، والكلمة العليا هي `value`، والبايت المنخفض من `x3` هو `hasLimit`.
6. constructors عند `0x10185b90/0x10185b9c/0x10185bac` تكتب الحقول بهذا الترتيب.
7. `CraftingContainerManagerController` يستخدم slot 23 مختلفًا (`0x101480dc` في هذه المكتبة)، لكنه يحفظ `x2/x3` ثم يستدعي نفس التنفيذ المشترك بنفس ABI.

غياب رموز C++ في مكتبة مقشّرة يعطي `UNKNOWN`، ولا يعتبر فشلًا. الحكم يعتمد على شكل الكود نفسه.

## التشغيل

```bash
python3 scripts/verify_handle_drop.py /path/to/libminecraftpe.so --verbose
python3 scripts/verify_handle_drop.py /path/to/libminecraftpe.so --json report.json
python3 scripts/verify_manager_vtables.py /path/to/libminecraftpe.so --json managers.json
python3 scripts/verify_handle_drop.py --selftest
```

الـselftest يعمل دائمًا على كلمات AArch64 حقيقية مضمّنة. إذا وُجد fixture عبر المشروع، يتحقق أيضًا من مشي ELF و vtable كاملًا. ويبنيه `scripts/run_tests.sh` تلقائيًا عندما يتوفر مترجم AArch64:

```bash
clang++ --target=aarch64-linux-gnu -shared -fPIC -O2 \
    tests/fixtures/fake_manager_controller.cpp -o tests/fixtures/fake_manager.so
```

## Colab

افتح `tools/autoarmor_drop_colab.ipynb`. الإصدار المطلوب للأداة هو **11**. تبحث الخلية عن المكتبة تلقائيًا في Drive، وتحذف أي نسخة قديمة من الأداة قبل تشغيل النسخة الجديدة.

## قراءة النتيجة

| الحكم | المعنى |
|---|---|
| `CONSISTENT` | slot 23 والـwrapper والتنفيذ المشترك يطابقون ABI المدعوم |
| `WRONG-TABLE` | الجدول أو الشكل مختلف؛ لا تستخدم الدروب على هذا البناء |
| `MISSING` | لم يُجد الجدول أو الـslot |

النتيجة المتوقعة على المكتبة المرفقة هي `CONSISTENT`، مع `UNKNOWN` لكل الرموز لأن المكتبة مقشّرة.
