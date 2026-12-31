const fs=require('fs'),cp=require('child_process'),path=require('path');
const projectRoot=path.resolve(__dirname,'..');
const h=fs.readFileSync(path.resolve(projectRoot,'../shaawi-editor.html'),'utf8');const m=h.match(/<script>([\s\S]*)<\/script>/)[1];new Function(m);
const run=new Function(m.slice(m.indexOf('class ShaawiError'),m.indexOf('let activeRunToken'))+'return runShaawi;')();
const EX=new Function('return '+m.slice(m.indexOf('const EXAMPLES = ')+17,m.indexOf('\n      };',m.indexOf('const EXAMPLES = '))+8).replace(/;\s*$/,''))();
const dir=projectRoot+path.sep;
const io={onOutput(){},onWeb(){},async onDraw(){},async onInput(){return '5'}};
async function js(src){try{const r=await run(src,2000000,io);return r.output.map(x=>x+'\n').join('')}catch(e){return 'REJECTED'}}
function c(src){fs.writeFileSync('/tmp/c.shaawi',src);try{const bin='\"'+path.join(projectRoot,'shaawi')+'\"';cp.execSync(bin+' build /tmp/c.shaawi -o /tmp/c.swb',{stdio:'pipe'});return cp.execSync(bin+' run /tmp/c.swb',{stdio:'pipe'}).toString()}catch(e){return 'REJECTED'}}
(async()=>{let n=0,bad=[];
 const files=['examples/','tests/diff/'].flatMap(d=>fs.readdirSync(path.join(projectRoot,d)).filter(f=>f.endsWith('.shaawi')).map(f=>path.join(projectRoot,d,f)));
 const extra=['اطبع 7/2\nاطبع 6/2\nاطبع 100000000.0*100000000000.0\nاطبع 1.0/3\nاطبع -7%3\n','متغير س = 1\nس = "a"\n','ثابت س = 1\nس = 2\n','دع س = 1\nدالة ف()\n ارجع س\nنهاية\n','اطبع ٤٥.٦\n','اطبع 9223372036854775807 + 1\n','اطبع 1\nتوقف\n'];
 for(const src of [...files.map(f=>fs.readFileSync(f,'utf8')),...extra]){n++;const a=c(src),b=await js(src);if(a!==b)bad.push([src.slice(0,100),a.slice(0,80),b.slice(0,80)])}
 console.log('compared',n,'diff',bad.length);bad.slice(0,8).forEach(x=>console.log(JSON.stringify(x)));
 let fail=0;for(const [k,src] of Object.entries(EX)){try{await run(src,2000000,io)}catch(e){fail++;console.log('SAMPLE',k,e.message,e.line,JSON.stringify(src.split('\n')[(e.line||1)-1]))}}
 console.log('samples',Object.keys(EX).length,'failed',fail,'(oob is an intentional error sample)');process.exit(bad.length||fail>1?1:0);
})();
