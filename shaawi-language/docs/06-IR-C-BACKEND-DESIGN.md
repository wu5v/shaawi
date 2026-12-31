# تصميم مولّد C من الـ IR (`ir_c_backend.c/.h`)

**الهدف:** استبدال `compile_file()` القديم في `shaawi.c` بمولّد يقرأ `SwIrModule` المتحقق منه (`sw_ir_verify`) ويُخرج كود C11 محمول يعمل بدون الاعتماد على VM، بحيث يدعم كل ميزات اللغة (الدوال، القوائم، القواميس، `for-in`) ويطابق مخرجات VM حرفياً.

## 1. الواجهة المقترحة

```c
// ir_c_backend.h
#ifndef SHAAWI_IR_C_BACKEND_H
#define SHAAWI_IR_C_BACKEND_H

#include "ir.h"

int sw_ir_emit_c(const SwIrModule *mod, const char *output_path, SwAstError *error);

#endif
```

الربط داخل `shaawi.c`:
- `./shaawi compile in.shaawi -o out.c` يستخدم `sw_ir_emit_c` كمسار افتراضي.
- `./shaawi compile --legacy in.shaawi -o out.c` يبقي `compile_file()` القديم للتراجع.

## 2. تمثيل القيم في الـ C runtime المدمج

لأن الـ IR الحالي (`ir.h`) يعمل بنمط المكدس وبقيم ديناميكية في `locals[]`، أسرع وأنظف بداية هي تضمين runtime صغير (`sw_rt`) في رأس ملف C الناتج يحتوي على:
- `typedef enum { SW_NULL, SW_BOOL, SW_INT, SW_FLOAT, SW_STR, SW_LIST, SW_DICT, SW_ITER } SwKind;`
- `typedef struct SwVal { SwKind kind; union { int b; int64_t i; double f; SwStr *s; SwList *l; SwDict *d; SwIter *it; } as; } SwVal;`
- دوال مساعدة مطابقة دلالياً لـ `vm.c`:
  - `sw_add` (يسمح بجمع الأعداد ودمج النصوص بنفس سلوك VM).
  - `sw_print` (يطبع القوائم، القواميس، `true`/`false`، `null`، والأعداد الصحيحة/العشرية بنفس الصيغة).
  - `sw_get_item` / `sw_set_item` (فهرسة القوائم من **1** مع فحص الحدود، وتحويل مفاتيح القاموس إلى نص، وإعادة القيمة على المكدس أو تجاهلها بعد `IR_POP`).
  - `sw_iter_init` / `sw_iter_next` (لقطة ثابتة لقيم القائمة أو مفاتيح القاموس أو أحرف النص).
  - `sw_len` / `sw_push` / `sw_pop_item` / `sw_typeof`.

**ملاحظة الذاكرة (لا يحسم قرار D-003):** في النسخة الأولى للـ C runtime نستخدم **Arena allocator** بسيط أو قائمة تتبّع (Allocation list) تُحرّر عند نهاية `main()`، لأن هذا يمنع التسريبات في البرامج القصيرة ويُبقي قرار نموذج الذاكرة النهائي مفتوحاً كما في `DECISIONS.md`.

## 3. تحويل تعليمات `SwIrOp` (مقابل `ir.h`)

| مجموعة التعليمات | أسلوب التوليد في C |
|---|---|
| `IR_CONST_INT/FLOAT/STR/BOOL/NULL` | دفع ثابت `sw_int(...)` / `sw_str(...)` إلى مصفوفة مكدس محلية `SwVal sp_buf[]` |
| `IR_LOAD` / `IR_STORE` | قراءة/كتابة `locals[arg1]` |
| `IR_ADD/SUB/MUL/DIV/MOD/NEG/NOT` | استدعاء دوال `sw_*` مع نفس فحص القسمة على صفر و`INT64_MIN` |
| `IR_EQ/NE/LT/LE/GT/GE` | استدعاء `sw_cmp(...)` ودفع `SW_BOOL` |
| `IR_JMP` / `IR_JZ` | تسميات `L_<index>:` مع `goto L_<arg1>;` (مباشرة وآمنة لأن `sw_ir_verify` يفحص الأهداف) |
| `IR_CALL` | تجميع المعاملات في ترتيبها واستدعاء `sw_fn_<id>(args...)` ودفع النتيجة |
| `IR_RET` / `IR_RET_VOID` | `return sw_pop();` أو `return sw_null();` |
| `IR_MAKE_LIST` / `IR_MAKE_DICT` | سحب `arg1` عنصر/زوج وتكوين `SwList` / `SwDict` |
| `IR_GET_ITEM` / `IR_SET_ITEM` | استدعاء دوال الفهرسة والفحص المطابقة لـ VM |
| `IR_ITER_INIT` / `IR_ITER_NEXT` | نفس دلالات `vm.c` مع القفز إلى `arg1` عند انتهاء التكرار |
| `IR_LEN` / `IR_PUSH` / `IR_POP_ITEM` / `IR_TYPEOF` | دوال مدمجة في `sw_rt` |
| `IR_PRINT` / `IR_POP` / `IR_HALT` | `sw_print(...)`، خفض مؤشر المكدس، `return sw_null();` |

## 4. معايير القبول (قبل الاعتماد)
1. **اختبار التكافؤ الكامل:** لكل ملف في `examples/*.shaawi` و`tests/diff/*.shaawi` يجب أن يتطابق ناتج:
   `./shaawi compile f -o out.c && cc -std=c11 -O2 out.c -o out && ./out`
   مع ناتج:
   `./shaawi build f -o out.swb && ./shaawi run out.swb`
   **بايت ببايت**.
2. **صفر تحذيرات** عند ترجمة ملف C الناتج بـ `-std=c11 -Wall -Wextra -Wpedantic`.
3. **نظافة الذاكرة** تحت `ASan/UBSan` لبرنامج يحتوي على حلقات وقوائم وقواميس وتكرار `for-in`.

## 5. الإيجابيات والسلبيات بصراحة
- **الإيجابيات:**
  - يغلق فجوة `compile -o out.c` بحيث يصير للمسار الجديد هدفان (SWB + C).
  - يستفيد من تحسينات GCC/Clang فوراً للوصول إلى ملف تنفيذي أصلي (Native) بدون كتابة مولّد لغة آلة معقد.
  - أسهل في التصحيح والمراجعة من LLVM IR، ويُستخدم كمرجع سهل للنقل لاحقاً.
- **السلبيات:**
  - المكدس الديناميكي `SwVal` أبطأ من كود C المكتوب بأنواع ثابتة مباشرة (إلى أن نضيف تمريرات تخصص الأنواع في الـ IR).
  - يحتاج مترجم C مثبتاً على جهاز المستخدم لتحويل `.c` إلى ملف تنفيذي.
  - يضيف ملفاً جديداً (`ir_c_backend.c`) يتطلب صيانة تطابق سلوك `vm.c` عند كل ميزة جديدة (يخففه اختبار التكافؤ التلقائي).
