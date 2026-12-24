/* Embeds the GalaxyMenu payload ELF into the home-screen app, so the app is
 * self-contained. The path is relative to this file's directory at build time. */
	.section .rodata
	.global galaxymenu_payload
	.balign 16
galaxymenu_payload:
	.incbin "GLXY00001.elf"
	.global galaxymenu_payload_end
galaxymenu_payload_end:
