# Generador de libros sintéticos con casos difíciles (UTF-8, acentos, bytes inválidos, símbolos).
BEGIN{
  srand(seed); V=4000
  for(i=1;i<=V;i++){ l=1+int(rand()*9); w=""; for(j=0;j<l;j++) w=w sprintf("%c",97+int(rand()*26)); voc[i]=w }
  voc[1]="the"; voc[2]="de"; voc[3]="and"; voc[4]="x1"; voc[5]="don"
  for(n=0;n<words;n++){
    w=voc[1+int(V*rand()*rand()*rand())]
    r=rand()
    if(r<0.06) w=toupper(substr(w,1,1)) substr(w,2)
    else if(r<0.08) w="_" w "_"
    else if(r<0.10) w="caf\303\251"                 # café
    else if(r<0.12) w="se\303\261or"                # señor
    else if(r<0.13) w="\303\211l"                   # Él
    else if(r<0.14) w="\303\234ber"                 # Über
    else if(r<0.15) w="\305\223uvre"                # œuvre
    else if(r<0.16) w="ni\303\261" w               # niñ + palabra
    else if(r<0.17) w=w "99"
    else if(r<0.175) w="a\303\227b" w              # × separa
    else if(r<0.18) w=w "\303"                      # byte líder suelto (UTF-8 inválido)
    else if(r<0.185) w="caf\351"                    # Latin-1 (inválido en UTF-8)
    sep=" "; r=rand()
    if(r<0.1) sep=", "; else if(r<0.15) sep=".\n"; else if(r<0.17) sep=" \342\200\224 "; else if(r<0.19) sep="\r\n"; else if(r<0.21) sep=" \302\277"
    printf "%s%s", w, sep
  }
}
