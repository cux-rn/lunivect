/* PoC-T1: Multi-script test corpus covering docs/text/01-text-system.md §9.
 * 12 script groups x 3 paragraphs = 36 paragraphs, plus 4 Han unification comparisons and 1 .notdef test.
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#ifndef POC_T1_CORPUS_H
#define POC_T1_CORPUS_H

#include <stddef.h>

typedef struct CorpusItem {
    const char *id;
    const char *group;
    const char *lang;        /* BCP-47 language tag */
    const char *base_family; /* requested base font family */
    int base_rtl;            /* 0 = auto/LTR, 1 = RTL */
    float size_px;
    float max_width_px;
    const char *text;        /* UTF-8 */
} CorpusItem;

static const CorpusItem kCorpus[] = {
    /* ---- 1. Latin (combining diacritics, ligatures, punctuation, wrapping) ---- */
    {
        "latin_01", "Latin", "en-US", "Segoe UI", 0, 20.0f, 380.0f,
        "The quick brown fox jumps over the lazy dog. Office waffles, affluent fiends, and efficient profiles."
    },
    {
        "latin_02", "Latin", "fr-FR", "Segoe UI", 0, 20.0f, 380.0f,
        "Combining marks: e\xCC\x81 (NFD e+acute), a\xCC\x8A (a+ring), o\xCC\x88 (o+umlaut), n\xCC\x83 (n+tilde), Z\xCC\x8C\xCC\xA3 stacked marks."
    },
    {
        "latin_03", "Latin", "vi-VN", "Segoe UI", 0, 20.0f, 380.0f,
        "Tiếng Việt: Chữ Quốc ngữ có nhiều dấu thanh phức tạp trên cùng một nguyên âm."
    },

    /* ---- 2. Cyrillic ---- */
    {
        "cyrillic_01", "Cyrillic", "ru-RU", "Segoe UI", 0, 20.0f, 380.0f,
        "Съешь же ещё этих мягких французских булок, да выпей чаю. 1234567890."
    },
    {
        "cyrillic_02", "Cyrillic", "uk-UA", "Segoe UI", 0, 20.0f, 380.0f,
        "Жебракують філософи при ґанку церкви в Гадячі, ще й шатро їхнє п’яне знаємо."
    },
    {
        "cyrillic_03", "Cyrillic", "ru-RU", "Segoe UI", 0, 20.0f, 380.0f,
        "Современный кроссплатформенный интерфейс требует точной вёрстки кириллицы, тире — и «кавычек»."
    },

    /* ---- 3. Greek ---- */
    {
        "greek_01", "Greek", "el-GR", "Segoe UI", 0, 20.0f, 380.0f,
        "Ξεσκεπάζω την ψυχοφθόρα βδελυγμία. Ο ελληνικός πολιτισμός επηρέασε βαθιά την επιστήμη."
    },
    {
        "greek_02", "Greek", "el-GR", "Segoe UI", 0, 20.0f, 380.0f,
        "Η μορφοποίηση κειμένου με FreeType και HarfBuzz υποστηρίζει τόνους, διαλυτικά (ϊ, ϋ) και τελικό σίγμα (ς)."
    },
    {
        "greek_03", "Greek", "el-GR", "Segoe UI", 0, 20.0f, 380.0f,
        "Μαθηματική έκφραση: α + β = γ, Δx → 0, π ≈ 3.14159, Σ(k=1..n) = n(n+1)/2."
    },

    /* ---- 4. Simplified Chinese (zh-Hans) ---- */
    {
        "zh_hans_01", "zh-Hans", "zh-Hans", "Segoe UI", 0, 20.0f, 380.0f,
        "现代跨平台图形界面框架需要完整支持简体中文排版、标点避头尾禁则，以及中英文混排（如 HarfBuzz 15.2 与 FreeType 2.15）。"
    },
    {
        "zh_hans_02", "zh-Hans", "zh-Hans", "Segoe UI", 0, 20.0f, 380.0f,
        "行首不应出现句号、逗号或右括号。测试标点禁则：「中文引号」、《书名号》、！？……以及连续数字 2026-12-04。"
    },
    {
        "zh_hans_03", "zh-Hans", "zh-Hans", "Segoe UI", 0, 20.0f, 380.0f,
        "汉字统一性测试：直、骨、海、角、复、关、将、画、草、返、今、刃、次、误、曜。"
    },

    /* ---- 5. Traditional Chinese (zh-Hant) ---- */
    {
        "zh_hant_01", "zh-Hant", "zh-Hant", "Segoe UI", 0, 20.0f, 380.0f,
        "現代跨平台圖形介面框架需要完整支援繁體中文排版、標點避頭尾規則，以及中英文混排（如 DirectWrite 系統回退）。"
    },
    {
        "zh_hant_02", "zh-Hant", "zh-Hant", "Segoe UI", 0, 20.0f, 380.0f,
        "臺灣正體字形與簡體字形在相同碼位上存在結構差異，必須透過語言標籤選擇正確字體。"
    },
    {
        "zh_hant_03", "zh-Hant", "zh-Hant", "Segoe UI", 0, 20.0f, 380.0f,
        "漢字統一性對照：直、骨、海、角、復、關、將、畫、草、返、今、刃、次、誤、曜。"
    },

    /* ---- 6. Japanese (ja) ---- */
    {
        "ja_01", "Japanese", "ja", "Segoe UI", 0, 20.0f, 380.0f,
        "いろはにほへと、ちりぬるを。日本語の文章では漢字・ひらがな・カタカナが混在し、禁則処理が重要です。"
    },
    {
        "ja_02", "Japanese", "ja", "Segoe UI", 0, 20.0f, 380.0f,
        "レンダリングとシェーピング：Windows 11 環境で DirectWrite のフォントフォールバックを検証します。「括弧」や長音符（ー）。"
    },
    {
        "ja_03", "Japanese", "ja", "Segoe UI", 0, 20.0f, 380.0f,
        "漢字統合テスト：直・骨・海・角・復・関・将・画・草・返・今・刃・次・誤・曜。"
    },

    /* ---- 7. Korean (ko) ---- */
    {
        "ko_01", "Korean", "ko", "Segoe UI", 0, 20.0f, 380.0f,
        "다람쥐 헌 쳇바퀴에 타고파. 한글은 자음과 모음이 조합되어 음절 블록을 이루는 문자 체계입니다."
    },
    {
        "ko_02", "Korean", "ko", "Segoe UI", 0, 20.0f, 380.0f,
        "크로스 플랫폼 UI 프레임워크에서 한글(Hangul)과 영문(Latin), 숫자 12345의 혼용 줄바꿈을 확인합니다."
    },
    {
        "ko_03", "Korean", "ko", "Segoe UI", 0, 20.0f, 380.0f,
        "한글 자모와 문장부호: 「한국어」, 2026년 12월 4일 — 맑은 고딕(Malgun Gothic) 렌더링 비교."
    },

    /* ---- 8. Arabic (RTL, contextual joining, ligatures, LTR numbers/Latin) ---- */
    {
        "arabic_01", "Arabic", "ar-SA", "Segoe UI", 1, 20.0f, 380.0f,
        "السلام عليكم ورحمة الله وبركاته. هذا اختبار لتشكيل النص العربي والالتفاف التلقائي للأسطر."
    },
    {
        "arabic_02", "Arabic", "ar-SA", "Segoe UI", 1, 20.0f, 380.0f,
        "العربية مع أرقام 12345 وكلمات HarfBuzz 15.2 و FreeType 2.15 داخل فقرة من اليمين إلى اليسار."
    },
    {
        "arabic_03", "Arabic", "ar-SA", "Segoe UI", 1, 20.0f, 380.0f,
        "لام ألف: لا، الإسلام، الإعلام. تشكيل الحركات: بِسْمِ اللَّهِ الرَّحْمَٰنِ الرَّحِيمِ."
    },

    /* ---- 9. Hebrew (RTL, niqqud, mixed LTR) ---- */
    {
        "hebrew_01", "Hebrew", "he-IL", "Segoe UI", 1, 20.0f, 380.0f,
        "שלום עולם! דג סקרן שט בים מאוכזב ולפתע מצא חברה. זהו מבחן עימוד בעברית מימין לשמאל."
    },
    {
        "hebrew_02", "Hebrew", "he-IL", "Segoe UI", 1, 20.0f, 380.0f,
        "עברית עם ניקוד: שָׁלוֹם, בְּרֵאשִׁית בָּרָא אֱלֹהִים אֵת הַשָּׁמַיִם וְאֵת הָאָרֶץ."
    },
    {
        "hebrew_03", "Hebrew", "he-IL", "Segoe UI", 1, 20.0f, 380.0f,
        "טקסט דו-כיווני: גרסה 2.15 של FreeType ו-HarfBuzz 15.2 (2026) עובדות יחד."
    },

    /* ---- 10. Devanagari (complex conjuncts, reordered i-matra, reph) ---- */
    {
        "devanagari_01", "Devanagari", "hi-IN", "Segoe UI", 0, 20.0f, 380.0f,
        "नमस्ते दुनिया! देवनागरी लिपि में संयुक्ताक्षर और मात्राओं का सही स्थान निर्धारण आवश्यक है।"
    },
    {
        "devanagari_02", "Devanagari", "hi-IN", "Segoe UI", 0, 20.0f, 380.0f,
        "संयुक्त व्यंजन: क्षत्रिय, त्रिशूल, ज्ञान, कर्म, धर्म, राष्ट्र, विद्यालय, स्वातंत्र्य, श्रीमान।"
    },
    {
        "devanagari_03", "Devanagari", "hi-IN", "Segoe UI", 0, 20.0f, 380.0f,
        "इ-मात्रा क्रम परिवर्तन: कि, वि, नि, स्थिति, विकास, विज्ञान, हिंदी और English 123 मिश्रित पाठ।"
    },

    /* ---- 11. Thai (no-space line breaking, stacked tone/vowel marks) ---- */
    {
        "thai_01", "Thai", "th-TH", "Segoe UI", 0, 20.0f, 380.0f,
        "ภาษาไทยไม่มีช่องว่างระหว่างคำการตัดบรรทัดจึงเป็นความท้าทายสำคัญของระบบจัดเรียงข้อความ"
    },
    {
        "thai_02", "Thai", "th-TH", "Segoe UI", 0, 20.0f, 380.0f,
        "การวางวรรณยุกต์และสระซ้อน: น้ำญี่ปุ่น, ก็ได้, ปู่ย่าตายาย, ผู้ใหญ่หาผ้าใหม่ให้สะใภ้ใช้คล้องคอ"
    },
    {
        "thai_03", "Thai", "th-TH", "Segoe UI", 0, 20.0f, 380.0f,
        "ทดสอบภาษาไทยผสมอังกฤษ HarfBuzz และ FreeType สำหรับระบบ UI ปี 2569 (2026) อย่างถูกต้อง"
    },

    /* ---- 12. Emoji (ZWJ, skin-tone modifiers, flags; monochrome outline/fallback in PoC-T1) ---- */
    {
        "emoji_01", "Emoji", "en-US", "Segoe UI", 0, 20.0f, 380.0f,
        "ZWJ sequences: \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6 (family), \xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB (technologist), \xF0\x9F\x8F\xB3\xEF\xB8\x8F\xE2\x80\x8D\xF0\x9F\x8C\x88 (rainbow flag)."
    },
    {
        "emoji_02", "Emoji", "en-US", "Segoe UI", 0, 20.0f, 380.0f,
        "Skin tones: \xF0\x9F\x91\x8D \xF0\x9F\x91\x8D\xF0\x9F\x8F\xBB \xF0\x9F\x91\x8D\xF0\x9F\x8F\xBC \xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD \xF0\x9F\x91\x8D\xF0\x9F\x8F\xBE \xF0\x9F\x91\x8D\xF0\x9F\x8F\xBF and wave \xF0\x9F\x91\x8B\xF0\x9F\x8F\xBD."
    },
    {
        "emoji_03", "Emoji", "en-US", "Segoe UI", 0, 20.0f, 380.0f,
        "Flags & mixed: \xF0\x9F\x87\xA8\xF0\x9F\x87\xB3 \xF0\x9F\x87\xAF\xF0\x9F\x87\xB5 \xF0\x9F\x87\xBA\xF0\x9F\x87\xB8 \xF0\x9F\x87\xAC\xF0\x9F\x87\xA7 + text \xE2\x9D\xA4\xEF\xB8\x8F \xF0\x9F\x9A\x80 2026."
    },

    /* ---- Extra A: Han Unification (identical UTF-8 codepoints, 4 different BCP-47 tags) ---- */
    {
        "han_unify_zh_hans", "HanUnification", "zh-Hans", "Segoe UI", 0, 26.0f, 380.0f,
        "zh-Hans: 直骨海角次今刃返草誤曜門復關"
    },
    {
        "han_unify_zh_hant", "HanUnification", "zh-Hant", "Segoe UI", 0, 26.0f, 380.0f,
        "zh-Hant: 直骨海角次今刃返草誤曜門復關"
    },
    {
        "han_unify_ja", "HanUnification", "ja", "Segoe UI", 0, 26.0f, 380.0f,
        "ja: 直骨海角次今刃返草誤曜門復關"
    },
    {
        "han_unify_ko", "HanUnification", "ko", "Segoe UI", 0, 26.0f, 380.0f,
        "ko: 直骨海角次今刃返草誤曜門復關"
    },

    /* ---- Extra B: Missing glyph / .notdef test ---- */
    {
        "notdef_01", "Notdef", "en-US", "Segoe UI", 0, 20.0f, 380.0f,
        "Fallback exhausted test: [\xEE\x80\x81] [\xF3\xBF\xBF\xB0] [\xF0\x92\x80\x80] end."
    }
};

static const size_t kCorpusCount = sizeof(kCorpus) / sizeof(kCorpus[0]);

#endif /* POC_T1_CORPUS_H */
