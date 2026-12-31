# لغة شاوي — المترجم والآلة الافتراضية

يحتوي هذا المجلد على مترجم شاوي بلغة C وفق مسار **AST → IR → SWBC 1.1** كمسار افتراضي، مع الإبقاء على مترجم **Stage 0** كخط رجوع عبر `--legacy`. امتداد `.swb` يعني **Shaawi Bytecode**، وهو ملف تعليمات وسيطة محمولة تشغّلها الآلة الافتراضية (VM).

## البناء والاختبار

```sh
make
make test
```

تشمل `make test`:
- `scripts/diff-test.sh` (المقارنة التفاضلية بين v1 وv2 على ملفات `tests/diff/`).
- `ast_frontend_test` (اختبارات التحليل والنطاقات والأنواع).
- `ir_test` و`ir_e2e_test` (اختبارات الـ IR وتوليد SWBC 1.1 وتشغيله).
- `vm_test` (54 حالة اختبار للـ VM).
- بناء وتشغيل أمثلة `examples/*.shaawi` و`examples/v2/` بما فيها `grades-report.shaawi` و`persistent-notes.shw` و`users-json.shw` و`try-catch.shw` و`strings-demo.shw` و`namespaces-demo.shw` و`throw-demo.shw` و`stdlib-math-list.shw` بتطابق VM مقابل C11 (مع `make fuzz`).

## أوامر CLI

```sh
# التشغيل المباشر (الامتداد الأساسي .shw، مع دعم .shaawi)
./shaawi main.shw [--max-steps N]

# المسار الافتراضي (AST/IR -> SWBC 1.1)
./shaawi build program.shw -o program.swb
./shaawi compile program.shw -o program.swb

# تشغيل البرنامج
./shaawi run program.swb [--max-steps N]

# المسار القديم (Stage 0)
./shaawi build --legacy program.shaawi -o program.swb
./shaawi compile program.shaawi -o program.c   # كود C11 عبر IR
./shaawi compile program.shaawi -o program     # ملف تنفيذي مباشر
./shaawi compile --legacy program.shaawi -o program.c
```

## القواعد الحالية المعتمدة (`docs/DECISIONS.md`)

- **D-001**: الكلمات العربية والإنجليزية تتحول لنفس التمثيل الداخلي (جدول موحّد في `keywords.h`).
- **D-006**: تقبل الأرقام الغربية `0-9` والعربية الهندية `٠-٩` في الشيفرة، وترفض الأرقام الفارسية `۰-۹`.
- **D-007**: ترميز المصدر UTF-8.
- **D-009**: تُعامل الهمزات (`أ / إ / آ`) كـ `ا` في **الكلمات المحجوزة فقط**، بينما تبقى أسماء المتغيرات والنصوص كما كُتبت.
- **D-010**: المفتاح المجرّد داخل القاموس يُقرأ كتعبير/متغير (مثل Stage 0).
- **D-011**: مترجم AST/IR هو الافتراضي، و`--legacy` يختار Stage 0، والمحرر يتبع نفس القواعد الأساسية (`tests/editor-conformance.js`).

## أبرز ميزات اللغة المدعومة

- كتابة بدون أقواس زائدة: `ثابت`/`متغير`/`دع`، `اطبع تعبير`، `اذا ... والا ... نهاية`، `طالما ... نهاية`، `لكل ... من ... الى ... نهاية`، `لكل ... في ... نهاية`، `دالة ... نهاية`، `ارجع`، `توقف`، `استمر`.
- قوائم ديناميكية `[...]` بفهرسة تبدأ من **1**، وقواميس مرتبة `{مفتاح: قيمة}`، وسجلات `سجل`/`struct` مع الوصول والتعديل بالنقطة (`.`)، ودوال مدمجة: `طول`/`len`، `اضف`/`push`، `احذف`/`pop`، `نوع`/`type`، `اقرأ`/`input`.
- دوال المكتبة القياسية (`OP_SYS = 0x62`): `اقرأ_ملف`/`read_file`، `اكتب_ملف`/`write_file`، `وقت`/`time`، `عشوائي`/`random`، `نص`/`str`، `رقم`/`num`، `فك_json`/`json_decode`، `نص_json`/`json_encode`، `تقسيم`/`split`، `يحتوي`/`contains`، `استبدال`/`replace`، `قص`/`trim`، `دمج`/`join`، `جذر`/`sqrt`، `مطلق`/`abs`، `تقريب`/`round`، `قوة`/`pow`.
- فحص نطاقات وأنواع ثابت في مسار AST/IR قبل توليد البايت كود (يرفض مثلاً تكرار غير قابل للتكرار أو تعديل ثابت أو عدد معاملات خاطئ وقت الترجمة).
- تدعم VM إصداري `SWBC 1.0` و`1.1`، مع حدود ذاكرة ومكدس وميزانية خطوات وعمق استدعاء (400).

## الحدود الحالية

- خيار `compile ... -o out.c` و`compile ... -o program` يعملان الآن عبر مسار **IR → C11** مع تضمين `runtime/sw_rt.h` داخل المترجم وقت البناء؛ `--legacy` يختار Stage 0 القديم.
- **مكتمل الآن:** الإدخال (`اقرأ`/`input`) يعمل في المترجم والـ VM وكود C11، وقسم خرائط الأسطر `SWL1` يعمل لإظهار `(line N)` عند أخطاء التشغيل، والاستيراد (`استورد`/`import`) يعمل عبر كل الأهداف.
- محرر الويب (`shaawi-editor.html`) يعمل بمفسر JS منفصل، ومطابقته مع مترجم C تُفحص عبر `tests/editor-conformance.js`.
- مسار `compile ... -o program` يولّد ملفاً تنفيذياً أصلياً عبر C11؛ لا توجد بعد: إدارة ذاكرة حقيقية (refcount/GC) في C11، فحص صارم لحقول `سجل` وقت الترجمة، والشبكة (HTTP).

## الوثائق الهندسية (`docs/`)
- `01-LANGUAGE-SPEC-DRAFT.md`: مسودة مواصفات اللغة والأنواع.
- `02-COMPILER-ARCHITECTURE.md`: معمارية المترجم المستهدفة.
- `03-MEMORY-RESEARCH-PLAN.md`: خطة مقارنة نماذج الذاكرة.
- `04-PLATFORM-STRATEGY.md`: استراتيجية المنصات الخمس.
- `05-AST-FRONTEND-STATUS.md`: حالة الواجهة الأمامية والـ IR الحالية.
- `06-IR-C-BACKEND-DESIGN.md`: تصميم الخطوة التالية (مولّد C من `SwIrModule`).
- `DECISIONS.md`: سجل القرارات المعتمدة والمؤجلة.

## التحديثات الجديدة (REPL، الشبكات، GC، FFI، وأدوات المطورين)

تم توثيق جميع الإضافات الجديدة بالتفصيل في [`docs/WHATS_NEW.md`](docs/WHATS_NEW.md)، وتشمل:
- جلسة **REPL** تفاعلية عبر `./shaawi` أو `./shaawi repl`.
- العمليات البتّية: `& | ^ << >> ~`.
- جامع قمامة **Mark-and-Sweep GC** في مسار C11 (مع `SHAAWI_MEM_TRACE=1` للتشخيص).
- صرامة السجلات (`سجل` بدون حقول مكررة وحماية `__type__`) وصيغة استدعاء التوابع `obj.fn(...)` (`UFCS`).
- دوال `OP_SYS 17..36`: نظام الملفات والبيئة (`exists`, `remove_file`, `mkdir`, `list_dir`, `env`, `exec`)، مقابس **TCP** (`tcp_connect`, `tcp_send`, `tcp_recv`, `tcp_close`, `tcp_listen`, `tcp_accept`)، التوقيت (`sleep_ms`, `time_ms`, `tcp_set_timeout`)، وجسر **C / FFI** (`dl_open`, `dl_close`, `ffi_call_num`, `ffi_call_int`, `ffi_call_str`).
- أدوات المطورين في `tools/`: منسّق الشيفرة `tools/shaawi-fmt.py` وإضافة VS Code في `tools/vscode-shaawi/`.
