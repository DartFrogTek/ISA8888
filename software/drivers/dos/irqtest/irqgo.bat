@echo off
rem Does the ISA card's interrupt reach the PC?  Writes IRQTEST.LOG.
rem   irqgo             every card that answers
rem   irqgo ne2k        one card: ne2k, fdc or gus
it8dos setup
if errorlevel 1 goto fail
irqtest %1 %2 %3 %4
goto end
:fail
echo The card setup failed, so irqtest was not started.
:end
