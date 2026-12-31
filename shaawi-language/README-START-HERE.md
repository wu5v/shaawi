# لغة شاوي — ابدأ من هنا

مشروع لغة شاوي منظم داخل مجلدات واضحة، ويضم مترجم **AST → IR → SWBC 1.1 / C11 / تنفيذي مباشر** مع إبقاء Stage 0 للتراجع عبر `--legacy`.

## هيكل المجلد
- `include/`: ملفات الترويسات (`keywords.h`, `ast_frontend.h`, `ir.h`, `ir_backend.h`, `ir_c_backend.h`, `vm.h`, `swb_compiler.h`).
- `src/`: ملفات المصدر (`shaawi.c`, `ast_frontend.c`, `ir.c`, `ir_backend.c`, `ir_c_backend.c`, `vm.c`, `swb_compiler.c`).
- `runtime/`: مكتبة التشغيل المستقلة لكود C11 الناتج (`sw_rt.h`).
- `tests/`: اختبارات الوحدة (`*_test.c`)، اختبارات المقارنة (`diff/`، تشمل `div-float`, `int-overflow`, `infinite-recursion`)، واختبار توافق المحرر (`editor-conformance.js`).
- `scripts/`: سكربتات التحقق (`diff-test.sh`, `check-baseline.sh`).
- `examples/`: أمثلة عربية وإنجليزية متوافقة مع v1/v2، و`examples/v2/` لأمثلة الصياغة الحديثة بدون أقواس.
- `docs/`: مواصفات اللغة، المعمارية، مواصفة البايت كود، سجل القرارات (`DECISIONS.md`)، وتقارير المراحل.
- `.gitignore` و`LICENSE` (MIT).

## البناء والاختبار
```sh
make
make test
```

## الأوامر الأساسية
```sh
# تشغيل مباشر بأمر واحد (يدعم .shw و.shaawi)
./shaawi main.shw

# أو بناء بايت كود ثم تشغيله
./shaawi build examples/v2/grades-report.shaawi -o app.swb
./shaawi run app.swb [--max-steps 50000]

./shaawi compile examples/v2/grades-report.shaawi -o app.c
./shaawi compile examples/v2/grades-report.shaawi -o app
./app
```

> **ملاحظة حول أمثلة المحرر:** أمثلة الرسم والواجهات في `shaawi-editor.html` (`login3d`, `menus`, `particles`, `flower`, `website`) مخصصة لبيئة المتصفح فقط وليست جزءاً من لغة المترجم الأساسية.
