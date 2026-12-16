FROM debian:bookworm-slim
ARG SDK=https://github.com/vitasdk/autobuilds/releases/download/sdk-snapshot-20261128.981.1
ARG SAMPLES=https://raw.githubusercontent.com/vitasdk/samples/fe8fbef570f3280586c0c20157146e3faefb2181/common
ENV VITASDK=/opt/vitasdk PATH=/opt/vitasdk/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl bzip2 && rm -rf /var/lib/apt/lists/* \
 && T=vitasdk-bootstrap-$(uname -m)-linux-gnu.tar.bz2 && curl -fsSLO $SDK/$T && curl -fsSLO $SDK/$T.sha256 \
 && sha256sum -c $T.sha256 && mkdir -p $VITASDK /opt/samples && tar xjf $T -C $VITASDK --strip-components=1 && rm $T* \
 && cd /opt/samples && curl -fsSL --remote-name-all $SAMPLES/debugScreen.c $SAMPLES/debugScreen.h $SAMPLES/debugScreen_custom.h $SAMPLES/debugScreenFont.c
# vitaGL and vita/gfx dependencies pinned by commit. libshacccg.suprx is not included: users supply it on their consoles.
RUN apt-get update && apt-get install -y --no-install-recommends make && rm -rf /var/lib/apt/lists/* && mkdir /tmp/v && cd /tmp/v \
 && curl -fsSLO https://github.com/yifanlu/taiHEN/releases/download/v0.11/taihen.tar.gz \
 && echo "6a7d4592b983292e8b8c53c624fa800e33ff69fe06c9d267cafc33d0ded4d2a9  taihen.tar.gz" | sha256sum -c \
 && tar xzf taihen.tar.gz -C $VITASDK/arm-vita-eabi \
 && for r in Rinnegatamante/math-neon/0faab814782c071ff4015527f1ca955ab1ccc470 bythos14/SceShaccCgExt/d3c83efceedeca3be863d0c1f19bb145daf1685f \
      Rinnegatamante/vitaShaRK/df24065e65098b2d1ac533760109ad4367573f28 Rinnegatamante/vitaGL/a226645aa83088ec6824b3e2c695c9bdf5b51217; do \
      n=$(echo $r | cut -d/ -f2); mkdir $n; curl -fsSL https://github.com/${r%/*}/archive/${r##*/}.tar.gz | tar xz -C $n --strip-components=1 || exit 1; done \
 && make -C math-neon install && cd SceShaccCgExt && L=$VITASDK/arm-vita-eabi && cp include/*.h $L/include/ \
 && arm-vita-eabi-gcc -std=gnu11 -O2 -w -mcpu=cortex-a9 -fno-optimize-sibling-calls -Iinclude -c src/shacccg_ext.c \
 && arm-vita-eabi-g++ -O2 -w -mcpu=cortex-a9 -fno-optimize-sibling-calls -fno-exceptions -fno-rtti -fpermissive -Iinclude -c src/shacccg_ext_oop.cpp \
 && arm-vita-eabi-ar rcs $L/lib/libSceShaccCgExt.a *.o && cd .. \
 && make -C vitaShaRK install && make -C vitaGL -j4 NO_SPLASHSCREEN=1 install && rm -rf /tmp/v
