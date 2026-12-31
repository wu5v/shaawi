#ifndef SHAAWI_KEYWORDS_H
#define SHAAWI_KEYWORDS_H

#include <stddef.h>
#include <string.h>

/* Hamza forms (أ إ آ) are equivalent to ا in reserved words only.
 * Identifiers and string contents are never rewritten. */
static inline void sw_fold_keyword(char *word) {
    static const char *const reserved[] = {
        "اطبع", "دع", "متغير", "ثابت", "اذا", "والا", "نهاية", "لكل", "من", "الى", "في",
        "طالما", "بينما", "دالة", "ارجع", "توقف", "استمر", "تابع", "صح", "خطا", "فارغ",
        "ليس", "و", "او", "اكسر", "اكمل", "طول", "اضف", "احذف", "نوع", "اقرا", "استورد",
        "اقرا_ملف", "اكتب_ملف", "وقت", "عشوائي", "نص", "رقم", "جرب", "امسك", "ارمي",
        "فك_json", "نص_json", "تقسيم", "يحتوي", "استبدال", "قص", "دمج",
        "جذر", "مطلق", "تقريب", "قوة", "موجود", "حذف_ملف", "انشئ_مجلد", "قائمة_مجلد", "بيئة", "نفذ", "اتصال_tcp", "ارسال_tcp", "استقبال_tcp", "اغلاق_tcp", "استماع_tcp", "قبول_tcp", "انتظر", "وقت_مللي", "مؤقت_tcp", "تحميل_مكتبة", "اغلاق_مكتبة", "نداء_c_رقم", "نداء_c_صحيح", "نداء_c_نص"
    };
    char folded[32];
    size_t n = strlen(word);
    if (n >= sizeof(folded)) return;
    memcpy(folded, word, n + 1);
    for (size_t i = 0; i + 1 < n; i++) {
        unsigned char a = (unsigned char)folded[i], b = (unsigned char)folded[i + 1];
        if (a == 0xD8 && (b == 0xA2 || b == 0xA3 || b == 0xA5)) folded[i + 1] = (char)0xA7;
    }
    for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++) {
        if (strcmp(folded, reserved[i]) == 0) {
            memcpy(word, folded, n + 1);
            return;
        }
    }
}

#endif
