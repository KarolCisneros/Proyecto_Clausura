BEGIN{
  srand(seed); V=4000
  for(i=1;i<=V;i++){ l=1+int(rand()*9); w=""; for(j=0;j<l;j++) w=w sprintf("%c",97+int(rand()*26)); voc[i]=w }
  voc[1]="the"; voc[2]="of"; voc[3]="and"; voc[4]="x1"; voc[5]="don"
  for(n=0;n<words;n++){
    w=voc[1+int(V*rand()*rand()*rand())]
    r=rand()
    if(r<0.08) w=toupper(substr(w,1,1)) substr(w,2)
    else if(r<0.10) w="_" w "_"
    else if(r<0.12) w="caf\303\251"
    else if(r<0.14) w=w "99"
    sep=" "; r=rand()
    if(r<0.1) sep=", "; else if(r<0.15) sep=".\n"; else if(r<0.17) sep=" \342\200\224 "; else if(r<0.19) sep="\r\n"
    printf "%s%s", w, sep
  }
}
