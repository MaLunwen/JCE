# Fixed application entry controls

The public JCE_MAIN macro emits only register_desc_v1. Stock SDL/JNI hosts call
that fixed entry; application code calls the existing sized setter with its own
descriptor size. Legacy manual by-value factory objects must be rebuilt/migrated;
factory and macro translation units must use matching descriptor headers.

The behavioral fixture compiles the complete current Engine owner and the real
macro producer, then checks actual sized registration, short-prefix and partial
callback clearing without creating an Engine/window. Host cleanup controls use
complete current SDL/JNI owners with explicit native ports and separately check
that both call registration. Their omitted-registration variants fail ordinary
runtime assertions.

The four-way link matrix uses tiny entry-host and unrelated setter ports. Matched
entry names must link; legacy-consumer/current-host and current-consumer/legacy-
host combinations must fail on the required missing entry symbol. These are
intentional link-refusal evidence, never runtime-negative or old-layout execution
claims. No weak fallback, new descriptor-copy owner, SDK refresh or GPU is used.
