\ SPDX-License-Identifier: GPL-2.0-or-later
\ Boot scanout is initialized by the host at BAR1 + 0. OS 9 owns later modes.
fcode-version3
: vsa-xt $find 0= if -1 throw then ;
" depth-bits" vsa-xt cell+ value depth-cell
" line-bytes" vsa-xt cell+ value stride-cell
" openbios-video-width" vsa-xt cell+ value width-cell
" openbios-video-height" vsa-xt cell+ value height-cell
" fb8-fillrect" vsa-xt value fill-xt
: addresses " AAPL,address" get-my-property if -1 throw then ;
: first-int decode-int nip nip ;
addresses first-int value vsa-regs
" address" get-my-property if -1 throw then first-int value vsa-fb

external
: dimensions d# 640 d# 480 ;
: color!  ( r g b index -- )
  lbflip vsa-regs h# 50 + rl!
  swap d# 8 lshift or swap d# 16 lshift or
  lbflip vsa-regs h# 54 + rl!
;
: fill-rectangle ( color x y w h -- ) fill-xt execute ;

headerless
: vsa-install
  d# 8 depth-cell ! d# 640 stride-cell !
  dimensions height-cell ! width-cell !
  vsa-fb to frame-buffer-adr
  default-font set-font
  dimensions over char-width / over char-height / fb8-install
;
['] vsa-install is-install
end0
