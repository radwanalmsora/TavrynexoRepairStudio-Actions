# Tavrynexo Repair Studio

أداة ويندوز (C++ / Win32 أصلية، بدون أي اعتماديات خارجية) تعمل بالكامل دون اتصال:

1. **مُصلح الملفات (Offline Repair Studio)** — يفحص ويُصلح نسخة من: **MP4/MOV** و**MKV/WebM** و**ZIP**. الملف الأصلي لا يُعدَّل أبداً؛ يُكتب ملف جديد `name.repaired.ext`.
2. **كاشف ومُنظّف البقايا** — يقرأ قواعد JSON (`rules/leftovers.json`، 35 قاعدة لأدوات التطوير والمحاكيات)، يعرض تقريراً بالأحجام والمخاطر، **وضع المحاكاة هو الافتراضي**، والحذف يتم بنقل العناصر إلى **حجر صحي قابل للاسترجاع**.

الواجهات: الإنجليزية، العربية (RTL كامل)، الإسبانية، اليابانية. الأنظمة: Windows 10 (1809+) و11 — **x64 و ARM64** (بناء أصلي لكل معمارية).

## كيف تُخرج ملف MSIX (خطوات سريعة)

1. ارفع **محتويات هذا المجلد** كما هي إلى جذر مستودع GitHub (يجب أن يظهر `.github/workflows/build-msix.yml` في الجذر).
2. من تبويب **Actions** → **Build MSIX (x64 + ARM64)** → **Run workflow** (يمكنك كتابة رقم الإصدار، مثل `1.0.0.0`؛ الرقم الرابع يجب أن يكون `0` للمتجر).
3. بعد انتهاء التشغيل نزّل من أسفل صفحة التشغيل:
   - **`store-upload`** ← `TavrynexoRepairStudio_<ver>.msixbundle` و `.msixupload` (يحويان x64 + ARM64) — **هذا ما ترفعه لـ Partner Center**.
   - **`msix-x64`** و **`msix-arm64`** ← حزمة منفصلة لكل معمارية.
   - **`sideload-test`** ← نسخ موقّعة **بشهادة اختبار** لتجربتها على جهازك فقط (التعليمات داخل `README.txt` فيه).
4. المتجر: Partner Center → المنتج → Submission → **Packages** → ارفع `.msixbundle` (أو `.msixupload`). المتجر يوقّع الحزمة بنفسه، لذلك لا تحتاج شهادة.

قيم الهوية (Identity Name / Publisher / PublisherDisplayName) موجودة في `packaging/AppxManifest.xml` كما أعطيتها. الـ PFN وPackage SID وStore ID تُشتق تلقائياً من الهوية ولا تُكتب في الـ manifest.

### ملاحظات مهمة للتقديم على المتجر
- الحزمة تعلن قدرتين مقيّدتين: `runFullTrust` (تطبيق Win32) و`unvirtualizedResources` (بدونها ينقل MSIX عمليات الحذف/الكتابة في `AppData` إلى نسخة افتراضية خاصة بالحزمة، فلا تؤثر على بقايا البرامج الأخرى). قد تُطلب منك مبررات؛ اكتب في **Notes for certification** مثلاً:
  > Desktop utility (Win32, full trust). The "Leftover cleaner" moves cache/config folders of already-uninstalled programs from the user's AppData/ProgramData into a reversible quarantine folder; with file-system virtualization enabled these operations would only affect a private copy of the package. Every operation is user-initiated, starts in simulation mode, never touches system folders, and can be undone from the Quarantine tab. The app has no network access and collects no data.
- التطبيق لا يطلب أي قدرة شبكة، ولا يجمع بيانات (يمكنك ذكر ذلك في سياسة الخصوصية).
- صور القائمة جاهزة في `design/` (`store-icon-300.png`, `logo-1024.png`, `logo-wide.png`).

## ما الذي يُصلحه فعلاً (وما لا يُصلحه)

| الصيغة | يُصلح | لا يُصلح في هذا الإصدار |
|---|---|---|
| MP4/MOV | حقول أحجام الصناديق الخاطئة، بيانات زائدة/مقطوعة، ملف مقطوع مع وجود `moov` (تُقلَّم جداول العينات ويُعاد حساب المدة)، MP4 المجزّأ (fMP4) حتى آخر مقطع كامل | **غياب `moov` أو قطعه** (تسجيل انقطع قبل الإغلاق): يتطلب ملفاً مرجعياً سليماً من نفس الجهاز — يُعرض سبب واضح ولا يُنتج ملف وهمي |
| MKV/WebM | ملف مقطوع، مناطق تالفة (إعادة مزامنة)، حجم Segment غير معروف، إعادة بناء Cues وSeekHead وDuration | ملفات مشفّرة، تلف داخل بيانات الفيديو نفسها (يُصلَح الهيكل فقط) |
| ZIP | ضياع الدليل المركزي، ملف مقطوع (مع حفظ الجزء المقروء من آخر عنصر)، data descriptors، ZIP64، فحص CRC لكل عنصر دون استخراج | كلمات مرور/فك تشفير، أنواع ضغط غير DEFLATE لا يمكن التحقق منها (تُنسخ كما هي) |
| 7z / RAR | — | غير مدعومين (RAR صيغة مغلقة) |

## ما تم اختباره هنا وما لم يُختبر

- **اختُبر آلياً** (`tests/run_tests.py`، 21 اختباراً ناجحاً): المحللات والإصلاح على ملفات حقيقية تالفة (ffmpeg + zipfile)، التحقق بفك الترميز، منطق البقايا (المحاكاة، الحجر، الاسترجاع، رفض المجلدات المحمية، تخطي البرامج المثبتة)، واكتمال الترجمات الأربع.
- **ترجمة الواجهة** تم التحقق من أنها تُبنى وتُربط كملف Windows بالكامل (MinGW)، لكن **لم تُشغَّل على ويندوز حقيقي** (لا يتوفر هنا). عند أول تشغيل على جهازك أبلغني بأي ملاحظة شكلية أو سلوكية وأعدّلها.
- بناء **MSVC وARM64 ووحدة MSIX** يتم على GitHub Actions؛ إن فشلت خطوة فأرسل لي سطور الخطأ.

## هيكل المشروع

```
.github/workflows/build-msix.yml   سير عمل البناء والتغليف
CMakeLists.txt                     بناء x64 / ARM64 (MSVC، CRT ساكن)
src/core/                          النواة (محللات mp4/mkv/zip، inflate، البقايا، الترجمة)
src/cli/                           trs-cli (للاختبارات والأتمتة)
src/gui/                           الواجهة (Win32 + Common Controls 6، DPI عالي، RTL)
rules/leftovers.json               قواعد البقايا (قابلة للتحديث دون إعادة بناء)
packaging/                         AppxManifest.xml + صور الحزمة
scripts/                           تغليف MSIX وbundle وتوقيع الاختبار
resources/icons/                   أيقونات الواجهة والتطبيق (.ico)
tools/                             مولّد الأيقونات والشعار ومولّد النصوص
tests/run_tests.py                 الاختبارات
design/                            الشعار بأحجام للمتجر
```

## صيانة

- تعديل/إضافة نص أو لغة: `tools/gen_strings.py` ثم `python tools/gen_strings.py`.
- إعادة توليد الأيقونات والشعار: `python tools/make_assets.py` (يحتاج Pillow).
- إضافة قاعدة بقايا: أضفها إلى `rules/leftovers.json` (`risk=low` فقط يُحدَّد مسبقاً، وأي برنامج يظهر في «التطبيقات المثبتة» يُتخطّى دائماً).
- حدود الأمان داخل الكود (`ValidateTarget`): لا يُمَس إلا ما يقع تحت `%USERPROFILE%` أو `%LOCALAPPDATA%` أو `%APPDATA%` أو `%ProgramData%`، ولا يُمس أي مجلد حساس (Windows، Program Files، المستندات، سطح المكتب، …) ولا أي رابط/Junction.

## الإشعارات
- خوارزمية فك DEFLATE في `inflate.cpp` مبنية على أسلوب الفك الكنسي المعروف (puff، نطاق عام).
- الخط Inter (OFL) استُخدم فقط لرسم نص الشعار العريض عند توليد الصور؛ لا يُضمَّن في التطبيق.
