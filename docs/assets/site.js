(function(){
  "use strict";
  var reduceMotion = window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches;

  /* ---------- Hero 终端打字机动画 ---------- */
  var termBody = document.getElementById("termBody");
  var inputRow = termBody ? termBody.querySelector(".term-input") : null;
  var script = [
    {t:"out",  text:"MiniOS kernel started."},
    {t:"out",  text:"MiniOS 32-bit bare-metal shell v2.4"},
    {t:"dim",  text:"Type help for commands."},
    {t:"cmd",  text:"ver"},
    {t:"out",  text:"MiniOS 32-bit bare-metal shell v2.4"},
    {t:"cmd",  text:"dir"},
    {t:"out",  text:"README.TXT   108 bytes"},
    {t:"out",  text:"HELLO.TXT     35 bytes"},
    {t:"out",  text:"<DIR> DIR"},
    {t:"out",  text:"DEMO.BAT     394 bytes"},
    {t:"cmd",  text:"run demo.bat"},
    {t:"out",  text:"=== STAGE1 mkdir/write/dir ==="},
    {t:"out",  text:"Directory created: TESTDIR"},
    {t:"out",  text:"wrote 15 bytes to A.TXT"},
    {t:"cmd",  text:"rd TESTDIR"},
    {t:"err",  text:"rd: TESTDIR is not empty."},
    {t:"cmd",  text:"cd TESTDIR"},
    {t:"cmd",  text:"del A.TXT"},
    {t:"out",  text:"Deleted A.TXT"},
    {t:"cmd",  text:"cd .."},
    {t:"cmd",  text:"rd TESTDIR"},
    {t:"ok",   text:"Directory removed: TESTDIR"}
  ];
  var sleep = function(ms){ return new Promise(function(r){ setTimeout(r, ms); }); };

  function makeLine(item){
    var line = document.createElement("div");
    line.className = "t-line " + (item.t === "cmd" ? "cmd" : item.t);
    if(item.t === "cmd"){
      var p = document.createElement("span");
      p.className = "p";
      p.textContent = "C:/> ";
      var c = document.createElement("span");
      c.className = "t-cmd";
      line.appendChild(p);
      line.appendChild(c);
      return {el:line, textEl:c, full:item.text, type:"cmd"};
    }
    line.textContent = item.text;
    return {el:line, textEl:line, full:item.text, type:item.t};
  }

  async function play(){
    if(!termBody || !inputRow) return;
    // 清掉上一轮动画行（保留输入行）
    Array.prototype.slice.call(termBody.querySelectorAll(".t-line")).forEach(function(n){ n.remove(); });
    for(var i=0;i<script.length;i++){
      var item = script[i];
      var built = makeLine(item);
      termBody.insertBefore(built.el, inputRow);
      if(item.t === "cmd" && !reduceMotion){
        for(var k=0;k<item.text.length;k++){
          built.textEl.textContent = item.text.slice(0,k+1);
          await sleep(26);
        }
        built.el.classList.add("show");
        await sleep(200);
      }else{
        built.el.classList.add("show");
        await sleep(reduceMotion ? 0 : (item.t === "err" ? 260 : 110));
      }
    }
    if(!reduceMotion){
      await sleep(5200);
      play();
    }
  }
  if(reduceMotion){
    // 直接静态渲染全部行
    script.forEach(function(item){
      var built = makeLine(item);
      built.el.classList.add("show");
      termBody.insertBefore(built.el, inputRow);
    });
  }else{
    play();
  }

  /* ---------- 复制按钮 ---------- */
  document.querySelectorAll(".copy-btn").forEach(function(btn){
    btn.addEventListener("click", function(){
      var id = btn.getAttribute("data-copy");
      var target = id ? document.getElementById(id) : null;
      var text = target ? target.innerText : "";
      var done = function(){
        var old = btn.textContent;
        btn.textContent = (window.__miniLang && window.__miniLang.lang === "en") ? "Copied!" : "已复制";
        btn.classList.add("ok");
        setTimeout(function(){ btn.textContent = old; btn.classList.remove("ok"); }, 1600);
      };
      if(navigator.clipboard && navigator.clipboard.writeText){
        navigator.clipboard.writeText(text).then(done).catch(function(){ fallbackCopy(text, done); });
      }else{
        fallbackCopy(text, done);
      }
    });
  });
  function fallbackCopy(text, cb){
    var ta = document.createElement("textarea");
    ta.value = text; ta.style.position = "fixed"; ta.style.opacity = "0";
    document.body.appendChild(ta); ta.select();
    try{ document.execCommand("copy"); cb(); }catch(e){}
    document.body.removeChild(ta);
  }

  /* ---------- 截图灯箱 ---------- */
  var lb = document.getElementById("lightbox");
  var lbImg = document.getElementById("lbImg");
  var lbCap = document.getElementById("lbCap");
  var lbClose = document.getElementById("lbClose");
  document.querySelectorAll(".shot").forEach(function(fig){
    fig.addEventListener("click", function(){
      var img = fig.querySelector("img");
      var cap = fig.querySelector("figcaption");
      if(!img) return;
      lbImg.src = img.getAttribute("src");
      lbImg.alt = img.alt || "";
      lbCap.textContent = cap ? cap.innerText.replace(/\s+/g," ").trim() : "";
      lb.classList.add("open");
      document.body.style.overflow = "hidden";
    });
  });
  function closeLb(){ lb.classList.remove("open"); document.body.style.overflow = ""; lbImg.src = "data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7"; }
  lbClose.addEventListener("click", closeLb);
  lb.addEventListener("click", function(e){ if(e.target === lb) closeLb(); });
  document.addEventListener("keydown", function(e){ if(e.key === "Escape" && lb.classList.contains("open")) closeLb(); });

  /* 内容默认全部可见，不做滚动隐藏（保证截图 / SEO / 无 JS 均可读） */

  /* ---------- 导航高亮 ---------- */
  var navLinks = Array.prototype.slice.call(document.querySelectorAll("#navLinks a"));
  var sections = navLinks.map(function(a){ return document.querySelector(a.getAttribute("href")); }).filter(Boolean);
  if("IntersectionObserver" in window){
    var spy = new IntersectionObserver(function(entries){
      entries.forEach(function(en){
        if(en.isIntersecting){
          var id = "#" + en.target.id;
          navLinks.forEach(function(a){ a.classList.toggle("active", a.getAttribute("href") === id); });
        }
      });
    }, {rootMargin:"-45% 0px -50% 0px"});
    sections.forEach(function(s){ spy.observe(s); });
  }

  /* ---------- 回到顶部 ---------- */
  var toTop = document.getElementById("toTop");
  window.addEventListener("scroll", function(){
    toTop.classList.toggle("show", window.scrollY > 600);
  }, {passive:true});
  toTop.addEventListener("click", function(){ window.scrollTo({top:0, behavior: reduceMotion ? "auto" : "smooth"}); });
})();

;

/* 版本号以仓库 manifest.json 为准：同源 docs/manifest.json 优先，jsDelivr / raw 兜底，带超时 */
(function () {
  var SOURCES = [
    './manifest.json',
    'https://cdn.jsdelivr.net/gh/ceshidarui/MiniOS-Update@main/manifest.json',
    'https://raw.githubusercontent.com/ceshidarui/MiniOS-Update/main/manifest.json'
  ];
  var rel = null;
  function isEn(){ return document.documentElement.getAttribute('data-lang') === 'en'; }
  /* 双语节点：分别写 .zh / .en；旧结构则整体替换 */
  function setBi(el, zh, en){
    if (!el) return;
    var z = el.querySelector('.zh'), e = el.querySelector('.en');
    if (z && e) { z.textContent = zh; e.textContent = en; }
    else el.textContent = isEn() ? en : zh;
  }
  function render(r){
    if(!r) return;
    var v = 'v' + r.version;
    var fname = r.file ? r.file.split('/').pop() : ('mini-os-v' + r.version + '.zip');
    document.querySelectorAll('.dl-ver').forEach(function(e){ e.textContent = v; });
    var btn = document.querySelector('#download .btn-primary');
    if (btn && r.file) {
      btn.href = r.file;
      var sp = btn.querySelector('span');
            setBi(sp, '↓ 下载 ' + fname, '↓ Download ' + fname);
    }
    document.querySelectorAll('a[data-mirror]').forEach(function (a) {
      if (!r.file) return;
      var name = fname;
      if (a.dataset.mirror === 'ghfast') {
        a.href = 'https://ghfast.top/' + r.file;
        var g = a.querySelector('span');
                setBi(g, '↓ 镜像下载（github.com 打不开时用这个）', '↓ Mirror download (if github.com is blocked)');
      } else {
        a.href = './' + name;
        var p = a.querySelector('span');
                setBi(p, '↓ 本站下载', '↓ Download from this site');
      }
    });
    var sha = document.getElementById('shaText');
    if (sha && r.sha256) sha.textContent = r.sha256;
    var meta = document.querySelector('#download .dl-meta b');
        if (meta && r.size) setBi(meta, r.size.toLocaleString('en-US') + ' 字节', r.size.toLocaleString('en-US') + ' bytes');
  }
  async function load(){
    for (var i=0;i<SOURCES.length;i++){
      try {
        var ctrl = new AbortController();
        var to = setTimeout(function(){ try{ctrl.abort();}catch(e){} }, 6000);
        var resp = await fetch(SOURCES[i], {cache:'no-store', signal:ctrl.signal});
        clearTimeout(to);
        if (resp.ok) {
          var m = await resp.json();
          rel = (m.releases || [])[0];
          if (rel) { window.__miniRel = rel; render(rel); return; }
        }
      } catch(e) {}
    }
  }
  document.addEventListener('mini:langchange', function(){ if(rel) render(rel); });
  load();
})();

;

(function(){
  "use strict";
  var KEY = "minios-lang";
  var TITLE = {
    zh: "MiniOS · 32 \u4f4d\u88f8\u673a FAT12 \u64cd\u4f5c\u7cfb\u7edf",
    en: "MiniOS \u00b7 32-bit bare-metal FAT12 OS"
  };
  function cur(){ return document.documentElement.getAttribute("data-lang") === "en" ? "en" : "zh"; }
  function apply(l){
    var root = document.documentElement;
    root.setAttribute("data-lang", l);
    root.lang = (l === "zh") ? "zh-CN" : "en";
    document.title = TITLE[l];
    document.querySelectorAll("[data-en-alt]").forEach(function(el){
      el.setAttribute("alt", l === "en" ? el.getAttribute("data-en-alt") : el.getAttribute("data-zh-alt"));
    });
    document.querySelectorAll("[data-en-aria]").forEach(function(el){
      el.setAttribute("aria-label", l === "en" ? el.getAttribute("data-en-aria") : el.getAttribute("data-zh-aria"));
    });
    try { localStorage.setItem(KEY, l); } catch(e) {}
    document.dispatchEvent(new CustomEvent("mini:langchange", {detail:{lang:l}}));
  }
  function boot(){
    var btn = document.getElementById("langToggle");
    if (btn) btn.addEventListener("click", function(){ apply(cur() === "en" ? "zh" : "en"); });
    var s = null;
    try { s = localStorage.getItem(KEY); } catch(e) {}
    apply((s === "zh" || s === "en") ? s : cur());
  }
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", boot);
  else boot();
})();
