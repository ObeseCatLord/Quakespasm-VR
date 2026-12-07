import sys,numpy as np,mapio,pickle
ents=mapio.parse(sys.argv[1]); rec=[]
for ei,(kv,brs) in enumerate(ents):
    for bi,b in enumerate(brs):
        v=mapio.verts(b)
        if len(v): rec.append((ei,bi,v.min(0),v.max(0)))
pickle.dump((ents,rec),open(sys.argv[2],'wb'))
print(len(ents),len(rec))
