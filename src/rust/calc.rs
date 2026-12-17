//! calc: integer arithmetic for the `calc` command (src/calc.h).
//!
//! Recursive descent, one function per precedence level:
//!   expression := term (('+' | '-') term)*
//!   term       := factor (('*' | '/' | '%') factor)*
//!   factor     := '-' factor | '+' factor | '(' expression ')' | number
//! Arithmetic wraps around at 32 bits, as it does in C.
use core::ffi::{c_char, CStr};

type Error = &'static CStr;

struct Parser<'a> {
    text: &'a [u8],
    at: usize,
    depth: u32,
}

impl Parser<'_> {
    fn peek(&self) -> u8 {
        self.text.get(self.at).copied().unwrap_or(0)
    }

    fn skip_spaces(&mut self) {
        while self.peek() == b' ' {
            self.at += 1;
        }
    }

    fn number(&mut self) -> Result<i32, Error> {
        let (base, digits_from) = match (self.peek(), self.text.get(self.at + 1)) {
            (b'0', Some(b'x' | b'X')) => (16, self.at + 2),
            _ => (10, self.at),
        };
        self.at = digits_from;
        let mut value: u32 = 0;
        while let Some(digit) = (self.peek() as char).to_digit(base) {
            value = value.wrapping_mul(base).wrapping_add(digit);
            self.at += 1;
        }
        if self.at == digits_from {
            return Err(c"expected a number");
        }
        Ok(value as i32)
    }

    fn factor(&mut self) -> Result<i32, Error> {
        self.skip_spaces();
        self.depth += 1;
        if self.depth > 64 {
            return Err(c"expression too deeply nested");
        }
        let value = match self.peek() {
            b'-' => {
                self.at += 1;
                self.factor()?.wrapping_neg()
            }
            b'+' => {
                self.at += 1;
                self.factor()?
            }
            b'(' => {
                self.at += 1;
                let value = self.expression()?;
                self.skip_spaces();
                if self.peek() != b')' {
                    return Err(c"missing ')'");
                }
                self.at += 1;
                value
            }
            _ => self.number()?,
        };
        self.depth -= 1;
        Ok(value)
    }

    fn term(&mut self) -> Result<i32, Error> {
        let mut value = self.factor()?;
        loop {
            self.skip_spaces();
            let op = self.peek();
            if !matches!(op, b'*' | b'/' | b'%') {
                return Ok(value);
            }
            self.at += 1;
            let right = self.factor()?;
            value = match op {
                b'*' => value.wrapping_mul(right),
                _ if right == 0 => return Err(c"division by zero"),
                // wrapping_: i32::MIN / -1 overflows (and would fault on x86)
                b'/' => value.wrapping_div(right),
                _ => value.wrapping_rem(right),
            };
        }
    }

    fn expression(&mut self) -> Result<i32, Error> {
        let mut value = self.term()?;
        loop {
            self.skip_spaces();
            let op = self.peek();
            if op != b'+' && op != b'-' {
                return Ok(value);
            }
            self.at += 1;
            let right = self.term()?;
            value = if op == b'+' { value.wrapping_add(right) } else { value.wrapping_sub(right) };
        }
    }
}

/// Evaluates `text`. Returns 0 and sets *result, or -1 and sets *error.
#[no_mangle]
pub unsafe extern "C" fn calc_evaluate(text: *const c_char, result: *mut i32, error: *mut *const c_char) -> i32 {
    let mut parser = Parser { text: CStr::from_ptr(text).to_bytes(), at: 0, depth: 0 };
    let outcome = parser.expression().and_then(|value| {
        parser.skip_spaces();
        if parser.at < parser.text.len() { Err(c"unexpected character") } else { Ok(value) }
    });
    match outcome {
        Ok(value) => {
            *result = value;
            0
        }
        Err(message) => {
            *error = message.as_ptr();
            -1
        }
    }
}
