// Read dense world-standing samples from the layout corpus and identify visible height bands.
import fs from "node:fs";
import {pathToFileURL} from "node:url";

const [file, csv, pitchText, parser] = process.argv.slice(2);
const {parseBsp} = await import(pathToFileURL(parser));
const pitch = Number(pitchText);
const buffer = fs.readFileSync(file);
const bsp = parseBsp(Uint8Array.from(buffer).buffer);
const points = fs.readFileSync(csv,"utf8").trimEnd().split("\n").slice(1)
    .map(line=>line.split(",").slice(0,3).map(Number));
const index = new Map();
const key = (x,y) => `${x},${y}`;
points.forEach(([x,y], id) => {
    const k=key(x,y);
    if(!index.has(k)) index.set(k,[]);
    index.get(k).push(id);
});
const at=(x,y)=>index.get(key(x,y))??[];

const groups=[], group=new Int32Array(points.length).fill(-1);
for(let i=0;i<points.length;i++) {
    if(group[i]>=0)continue;
    const members=[i], id=groups.length;
    group[i]=id;
    for(const u of members) {
        const [x,y,z]=points[u];
        for(const [dx,dy] of [[pitch,0],[-pitch,0],[0,pitch],[0,-pitch]])
            for(const v of at(x+dx,y+dy)) {
                if(group[v]>=0 || Math.abs(points[v][2]-z)>8 || bsp.hit(points[u],points[v])<1)continue;
                group[v]=id;
                members.push(v);
            }
    }
    groups.push(members);
}

const minArea=12*32*32;
const pairs=new Map();
for(const [id,[x,y,z]] of points.entries()) {
    if(groups[group[id]].length*pitch*pitch<minArea)continue;
    for(let dx=-Math.floor(256/pitch)*pitch;dx<=256;dx+=pitch) for(let dy=-Math.floor(256/pitch)*pitch;dy<=256;dy+=pitch) {
        const r=Math.hypot(dx,dy);
        if(r>256)continue;
        for(const other of at(x+dx,y+dy)) {
            if(group[id]===group[other] || groups[group[other]].length*pitch*pitch<minArea)continue;
            const dz=points[other][2]-z;
            if(dz<64 || dz>192)continue;
            const k=`${group[id]},${group[other]}`;
            if(!pairs.has(k))pairs.set(k,{lower:group[id],upper:group[other],sharedColumns:0,sightPairs:0,lowerSeen:new Set(),upperSeen:new Set()});
            const pair=pairs.get(k);
            if(!r)pair.sharedColumns++;
            if(r<48 || bsp.hit(points[id],points[other])<1)continue;
            pair.sightPairs++;
            pair.lowerSeen.add(id);pair.upperSeen.add(other);
            pair.witness??=[points[id],points[other]];
        }
    }
}
const candidates=[...pairs.values()].filter(p=>p.lowerSeen.size>=4 && p.upperSeen.size>=4);
const rank=(p)=>p.lowerSeen.size+p.upperSeen.size;
const best=[...candidates].sort((a,b)=>rank(b)-rank(a)).slice(0,4).map(p=>({
    lowArea:groups[p.lower].length*pitch*pitch,highArea:groups[p.upper].length*pitch*pitch,
    overlap:p.sharedColumns*pitch*pitch,seen:[p.lowerSeen.size,p.upperSeen.size],witness:p.witness}));
console.log(JSON.stringify({map:file.split("/").at(-1),pitch,patches:groups.length,pairs:candidates.length,stacked:candidates.filter(p=>p.sharedColumns>=2).length,best}));
