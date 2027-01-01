# Super Monkey Ball Deluxe (53450038.1), 120 fps: the code smbd_120fps.py puts in the XBE's header page.
# Assembled at ORG; AT(x) is an address of the game as a target in this section.
.intel_syntax noprefix
.set ORG, 0x10B40
#define AT(x) start + ((x) - ORG)

# the game's
.set VBLANKS,     0x6E88C8   # its vblank count (callback 0x36370)
.set FRAMESTART,  0x6DD798   # that count when the frame began (0x2A6A0)
.set DEBUGFLAGS,  0x892114   # 0xA: paused; what's drawn then doesn't animate
.set POSMTX,      0x6DE550   # its GX layer's position matrices (3x4, 16 bytes an id)
.set POSDIRTY,    0x6DE4C0
.set MOVIE,       0x756080   # the movie player
.set MOVIEON,     0x756088   # (a byte) it plays
.set QUEUE,       0x7094A0   # the 2D overlay's sprites (80 bytes each, 800 at most) ...
.set QUEUED,      0x71B2F8   # ... and how many; its drawing (0x6A1E0) empties it, then fills it again
.set FADES,       0x72860C   # what that drawing counts on by itself: a screen fade (4 words), a cursor's
.set CURSOR,      0x6D010C
.set ALLOC,       0x3475A8   # the thunk of MmAllocateContiguousMemory

.text
start:
# ---- the variables, 0x80 bytes, whole cache lines away from the code: constants, then zeros (but for MAXREC) ----
.set NEARFAR, ORG            # a match: moved within [0] + [1] * its distance (squares), turned within
                             # [2] of the matrix's own square; the second pass takes [3] of the first
.set WALL,    ORG + 0x10     # halfway back, all of it
.set WPOS,    ORG + 0x20     # halfway back, the place alone (it turned too far)
.set MODE,    ORG + 0x30     # 1 while a stepped frame draws
.set MAINEND, ORG + 0x34     # 1 while the main loop ends a frame
.set LAST,    ORG + 0x38     # the vblank count the last step stands for
.set TRIED,   ORG + 0x3C     # the records were asked for
.set CURBUF,  ORG + 0x40     # this frame's records (64 bytes: two keys, the matrix at 16)
.set PREVBUF, ORG + 0x44     # the stepped frame's before
.set INDEX,   ORG + 0x48     # how many so far
.set PREVN,   ORG + 0x4C     # how many it had
.set OFF,     ORG + 0x50     # the last match's place less the matrix's own
.set MAXREC,  ORG + 0x54     # at most, a frame
.set KEPT,    ORG + 0x58     # the sprites a stepped frame began to draw with ...
.set KEPTN,   ORG + 0x5C     # ... and how many
.set AGAIN,   ORG + 0x60     # 1 while a frame between two steps draws
        .float  4.0, 0.01, 0.2, 0.0156
        .float  0.5, 0.5, 0.5, 0.5
        .float  0.0, 0.0, 0.0, 0.5
        .fill   9, 4, 0
        .long   2048
        .fill   10, 4, 0

# ---- the main loop's begin-frame (the call at 0x14F11) ----
# A frame that finds two vblanks since the last step steps (returns to the loop). One that doesn't is drawn
# and ended here, with the game as the last step left it, and the next one begins.
tick:
        cmp     dword ptr [TRIED], 0
        jne     again
        inc     dword ptr [TRIED]
grab:
        mov     eax, dword ptr [MAXREC]
        shl     eax, 7
        add     eax, 800 * 80
        push    eax
        call    dword ptr [ALLOC]
        test    eax, eax
        jnz     got
        shr     dword ptr [MAXREC], 1
        cmp     dword ptr [MAXREC], 128
        ja      grab
        jmp     again                   # no memory: drawn twice, not blended
got:
        mov     dword ptr [CURBUF], eax
        mov     ecx, dword ptr [MAXREC]
        shl     ecx, 6
        add     eax, ecx
        mov     dword ptr [PREVBUF], eax
        add     eax, ecx
        mov     dword ptr [KEPT], eax
again:
        call    AT(0x66DC0)
        mov     eax, dword ptr [VBLANKS]
        mov     ecx, eax
        sub     ecx, dword ptr [LAST]
        cmp     ecx, 2
        jb      between
        cmp     ecx, 4
        ja      behind
        add     dword ptr [LAST], 2
        ret
behind:
        mov     dword ptr [LAST], eax
        ret
between:
        call    AT(0x30F332)            # the C runtime's thread data: rand's seed is kept
        push    dword ptr [eax + 0x14]
        push    eax
        mov     eax, dword ptr [DEBUGFLAGS]
        push    eax
        or      dword ptr [DEBUGFLAGS], 2
        inc     dword ptr [AGAIN]
        mov     eax, dword ptr [KEPTN]
        mov     dword ptr [QUEUED], eax
        push    edi
        push    esi
        mov     edi, QUEUE
        mov     esi, dword ptr [KEPT]
        call    sprites
        pop     esi
        pop     edi
        call    AT(0x14C30)             # the draw
        push    dword ptr [CURSOR]
        push    dword ptr [FADES]
        push    dword ptr [FADES + 8]
        push    dword ptr [FADES + 12]
        call    AT(0x6A1E0)             # the overlay
        pop     dword ptr [FADES + 12]
        pop     dword ptr [FADES + 8]
        pop     dword ptr [FADES]
        pop     dword ptr [CURSOR]
        and     dword ptr [AGAIN], 0
        pop     eax
        test    al, 2
        jnz     1f
        and     dword ptr [DEBUGFLAGS], -3
1:      pop     eax
        pop     dword ptr [eax + 0x14]
        call    AT(0x66E00)
        call    endframe
        call    AT(0x31030)
        call    AT(0x68730)
        jmp     again

# ---- a stepped frame's draw (the call at 0x15037) ----
draw:
        mov     eax, dword ptr [QUEUED]
        mov     dword ptr [KEPTN], eax
        push    edi
        push    esi
        mov     edi, dword ptr [KEPT]
        mov     esi, QUEUE
        call    sprites
        pop     esi
        pop     edi
        mov     eax, dword ptr [CURBUF]
        test    eax, eax
        jz      AT(0x14C30)
        mov     ecx, dword ptr [PREVBUF]
        mov     dword ptr [PREVBUF], eax
        mov     dword ptr [CURBUF], ecx
        mov     eax, dword ptr [INDEX]
        mov     dword ptr [PREVN], eax
        xor     eax, eax
        mov     dword ptr [INDEX], eax
        mov     dword ptr [OFF], eax
        inc     dword ptr [MODE]
        call    AT(0x14C30)
        and     dword ptr [MODE], 0
        ret

# the overlay's sprites, from esi to edi (one of them is KEPT: nowhere without the memory)
sprites:
        cmp     dword ptr [KEPT], 0
        je      1f
        imul    ecx, dword ptr [KEPTN], 20
        rep     movsd
1:      ret

# ---- the overlay's text windows (0x73470) move on once a step ----
windows:
        cmp     dword ptr [AGAIN], 0
        jne     1b
        test    byte ptr [DEBUGFLAGS], 8
        jmp     AT(0x73477)

# ---- the main loop's end-frame (the call at 0x150D9) ----
endframe:
        inc     dword ptr [MAINEND]
        call    AT(0x66E40)
        and     dword ptr [MAINEND], 0
        ret

# ---- the wait after every swap (the call at 0x2A65D) ----
# The main loop's frames are paced by the swap. The game's other loops (loading, the modes with a loop of
# their own) step every frame: two vblanks each, as at 60 Hz. So does the main loop while a movie plays: its
# decoder's thread is an idle one, and runs only while this one waits in 0xE5990 (a vblank, if a movie plays).
pace:
        cmp     dword ptr [MAINEND], 0
        je      1f
        cmp     dword ptr [MOVIE], 0
        je      2f
        cmp     byte ptr [MOVIEON], 0
        je      2f
1:      call    AT(0xE5990)
        call    AT(0x36380)
        sub     eax, dword ptr [FRAMESTART]
        cmp     eax, 2
        jb      1b
2:      ret

# ---- the movie library's two vblank threads (the calls at 0x2C8AD0 and 0x2C8B50): sixty turns a second ----
vsync2:
        call    AT(0x31D960)
        jmp     AT(0x31D960)

# ---- GXLoadPosMtxImm(matrix, id) (0x31660) ----
posmtx:
        cmp     dword ptr [MODE], 0
        jne     1f
orig:   mov     eax, dword ptr [esp + 8]
        push    esi
        jmp     AT(0x31665)
1:      push    edx
        mov     edx, dword ptr [INDEX]
        cmp     edx, dword ptr [MAXREC]
        jb      2f
        pop     edx
        jmp     orig
2:      inc     dword ptr [INDEX]
        push    ebx
        push    ebp
        push    esi
        push    edi
        # its keys: who loads it into which id; what that code has at hand (its object, its model)
        lea     ecx, [ebx + esi*2]
        rol     ecx, 5
        xor     ecx, edi
        mov     eax, dword ptr [esp + 28]
        ror     eax, 8
        xor     eax, dword ptr [esp + 20]
        mov     esi, dword ptr [esp + 24]
        mov     edi, edx
        shl     edi, 6
        add     edi, dword ptr [CURBUF]
        mov     dword ptr [edi], eax
        mov     dword ptr [edi + 4], ecx
        sub     esp, 88                 # xmm0-4, then the limits for the place and the turn
        movups  [esp], xmm0
        movups  [esp + 16], xmm1
        movups  [esp + 32], xmm2
        movups  [esp + 48], xmm3
        movups  [esp + 64], xmm4
        # the record; xmm0: the squares of its columns (the turn's three, the place)
        movups  xmm0, [esi]
        movups  xmm1, [esi + 16]
        movups  xmm2, [esi + 32]
        movups  [edi + 16], xmm0
        movups  [edi + 32], xmm1
        movups  [edi + 48], xmm2
        mulps   xmm0, xmm0
        mulps   xmm1, xmm1
        mulps   xmm2, xmm2
        addps   xmm0, xmm1
        addps   xmm0, xmm2
        call    split                   # xmm0: the turn's sum, xmm1: the place's
        mulss   xmm1, dword ptr [NEARFAR + 4]
        addss   xmm1, dword ptr [NEARFAR]
        mulss   xmm0, dword ptr [NEARFAR + 8]
        movss   dword ptr [esp + 80], xmm1
        movss   dword ptr [esp + 84], xmm0
        # the last stepped frame's records around the place the last match gave: first those with both keys
        mov     ebp, edx
        add     ebp, dword ptr [OFF]
        xor     ebx, ebx
pass:   xor     ecx, ecx
search: lea     eax, [ecx + 1]          # 0, 1, -1 ... 12, -12
        shr     eax, 1
        test    cl, 1
        jnz     3f
        neg     eax
3:      add     eax, ebp
        cmp     eax, dword ptr [PREVN]
        jae     next
        shl     eax, 6
        add     eax, dword ptr [PREVBUF]
        mov     esi, dword ptr [edi]
        cmp     esi, dword ptr [eax]
        jne     next
        test    ebx, ebx
        jnz     4f
        mov     esi, dword ptr [edi + 4]
        cmp     esi, dword ptr [eax + 4]
        jne     next
4:      movups  xmm2, [eax + 16]
        movups  xmm3, [eax + 32]
        movups  xmm4, [eax + 48]
        movups  xmm0, [edi + 16]
        movups  xmm1, [edi + 32]
        subps   xmm2, xmm0
        subps   xmm3, xmm1
        movups  xmm0, [edi + 48]
        subps   xmm4, xmm0              # xmm2-4: from this one back to that
        movaps  xmm0, xmm2
        mulps   xmm0, xmm0
        movaps  xmm1, xmm3
        mulps   xmm1, xmm1
        addps   xmm0, xmm1
        movaps  xmm1, xmm4
        mulps   xmm1, xmm1
        addps   xmm0, xmm1
        call    split
        comiss  xmm1, dword ptr [esp + 80]
        jb      found   
next:   inc     ecx
        cmp     ecx, 25
        jb      search
        movss   xmm0, dword ptr [esp + 80]
        mulss   xmm0, dword ptr [NEARFAR + 12]
        movss   dword ptr [esp + 80], xmm0
        inc     ebx
        cmp     ebx, 2
        jb      pass
        xorps   xmm2, xmm2              # none: as it is
        movaps  xmm3, xmm2
        movaps  xmm4, xmm2
        jmp     store
found:  sub     eax, dword ptr [PREVBUF]
        shr     eax, 6
        sub     eax, edx
        mov     dword ptr [OFF], eax
        movups  xmm1, [WALL]
        comiss  xmm0, dword ptr [esp + 84]
        jb      5f
        movups  xmm1, [WPOS]
5:      mulps   xmm2, xmm1
        mulps   xmm3, xmm1
        mulps   xmm4, xmm1
store:  movups  xmm0, [edi + 16]
        addps   xmm2, xmm0
        movups  xmm0, [edi + 32]
        addps   xmm3, xmm0
        movups  xmm0, [edi + 48]
        addps   xmm4, xmm0
        mov     eax, dword ptr [esp + 88 + 28]
        mov     byte ptr [eax + POSDIRTY], 1
        mov     ecx, eax
        shl     ecx, 4
        movaps  [ecx + POSMTX], xmm2
        movaps  [ecx + POSMTX + 16], xmm3
        movaps  [ecx + POSMTX + 32], xmm4
        movups  xmm0, [esp]
        movups  xmm1, [esp + 16]
        movups  xmm2, [esp + 32]
        movups  xmm3, [esp + 48]
        movups  xmm4, [esp + 64]
        add     esp, 88
        pop     edi
        pop     esi
        pop     ebp
        pop     ebx
        pop     edx
        xor     ecx, ecx
        ret

# xmm0 (x, y, z, w): xmm0 = x + y + z, xmm1 = w (the lowest of each)
split:
        movaps  xmm1, xmm0
        shufps  xmm1, xmm1, 0xFF
        sub     esp, 16
        movups  [esp], xmm0
        addss   xmm0, dword ptr [esp + 4]
        addss   xmm0, dword ptr [esp + 8]
        add     esp, 16
        ret
end:
