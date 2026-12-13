/* pamcheck SERVICE USER < password: what xde-lock does (authenticate + account), exit 0 if accepted.
 * Used by tests/packages.sh on distros that do not package pamtester. */
#include <security/pam_appl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char pw[256];
static int conv(int n, const struct pam_message **m, struct pam_response **resp, void *d) {
	(void)d;
	struct pam_response *r = calloc(n, sizeof *r);
	for (int i = 0; i < n; i++)
		if (m[i]->msg_style == PAM_PROMPT_ECHO_OFF || m[i]->msg_style == PAM_PROMPT_ECHO_ON) r[i].resp = strdup(pw);
	*resp = r;
	return PAM_SUCCESS;
}
int main(int argc, char **argv) {
	if (argc < 3 || !fgets(pw, sizeof pw, stdin)) return 2;
	pw[strcspn(pw, "\n")] = 0;
	struct pam_conv c = { conv, NULL };
	pam_handle_t *h;
	if (pam_start(argv[1], argv[2], &c, &h) != PAM_SUCCESS) return 3;
	int rc = pam_authenticate(h, 0);
	if (rc == PAM_SUCCESS) rc = pam_acct_mgmt(h, 0);
	pam_end(h, rc);
	return rc == PAM_SUCCESS ? 0 : 1;
}
