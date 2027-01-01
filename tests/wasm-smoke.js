// يشغّل نسخة المتصفح فعلياً قبل النشر
const factory = require("../web/shaawi.js");
factory().then((m) => {
  const put = (s) => {
    const n = m.lengthBytesUTF8(s) + 1, p = m._malloc(n);
    m.stringToUTF8(s, p, n);
    return p;
  };
  const src = put('متغير اسم = "حسين"\nاطبع "مرحبا يا " + اسم\nاطبع 7 / 2\n');
  const out = m._malloc(4096), err = m._malloc(4096);
  const rc = m._shaawi_eval_js(src, 1000000, out, 4096, err, 4096);
  const got = m.UTF8ToString(out);
  if (rc !== 0 || got !== "مرحبا يا حسين\n3.5\n") {
    console.error("WASM smoke test failed", rc, got, m.UTF8ToString(err));
    process.exit(1);
  }
  console.log("WASM smoke test passed");
}).catch((e) => { console.error(e); process.exit(1); });
