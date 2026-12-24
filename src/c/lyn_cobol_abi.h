#ifndef LYN_COBOL_ABI_H
#define LYN_COBOL_ABI_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* GnuCOBOL 3.2 compiled subprograms (hyphens mangled to double underscores) */
extern int LYN__COBOL__VERSION(char *out64);
extern int LYN__FMT__MONEY(int64_t *cents, char *out32);
extern int LYN__HTML__ESCAPE__CHK(const char *in, int32_t *len, int32_t *needs_esc);
extern int LYN__AMORT__CALC(int64_t *principal_cents, int32_t *rate_bps,
                            int32_t *months, int32_t *fee_bps,
                            int32_t *is_flat, char *out_csv256);
extern int LYN__PAYROLL__CALC(int32_t *hours_x100, int32_t *cap_x100,
                              int32_t *rate_cents, char *out_csv128);
extern int LYN__CHECK__CRLF(const char *str, int32_t *len, int32_t *has_ctl);
extern int LYN__CHECK__REDIRECT(const char *url, int32_t *len,
                                int32_t *allow_ext, int32_t *is_safe);
extern int LYN__CHECK__DOTFILE(const char *path, int32_t *len, int32_t *is_blocked);

/* Clean C convenience wrappers */
void lyn_cob_version(char *buf, size_t cap);
void lyn_cob_fmt_money(int64_t cents, char *buf, size_t cap);

/* The one lock around everything that runs COBOL (recursive) */
void lyn_cobol_lock(void);
void lyn_cobol_unlock(void);
/* Lets go of it if this thread holds it (one level): true then, and the caller takes it again with lyn_cobol_lock */
bool lyn_cobol_let_go(void);

/* Plain byte checks (C, no lock, whole value) */
int  lyn_html_needs_escape(const char *s, size_t len);
int  lyn_has_crlf(const char *s, size_t len);
int  lyn_redirect_is_safe(const char *url, size_t len, int allow_external);
int  lyn_path_has_dotfile(const char *path, size_t len);

/* The same rules through the COBOL programs (fixed window) */
int  lyn_cob_html_needs_escape(const char *s, size_t len);
int  lyn_cob_check_crlf(const char *s, size_t len);
int  lyn_cob_check_redirect(const char *url, size_t len, int allow_external);
int  lyn_cob_check_dotfile(const char *path, size_t len);

typedef struct {
    double processing_fee;
    double net_proceeds;
    double monthly_payment;
    double total_interest;
    double total_payable;
} LynAmortResult;

typedef struct {
    double regular_pay;
    double overtime_pay;
    double total_pay;
} LynPayrollResult;

void lyn_cob_amort_calc(double principal, double annual_rate_pct, int months,
                        double fee_pct, int is_flat, LynAmortResult *out);
void lyn_cob_payroll_calc(double hours, double regular_cap, double hourly_rate,
                          LynPayrollResult *out);

#ifdef __cplusplus
}
#endif

#endif /* LYN_COBOL_ABI_H */
